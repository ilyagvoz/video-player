// A drive that is slow to answer, for the window tests (SlowDrive.h).
//
// The C library's file calls are defined here, in the test program: the
// dynamic linker finds a program's own definitions before a library's, for
// the calls Qt and the other libraries make too (the program exports them:
// tests/CMakeLists.txt). Each one waits if its path is under the slow
// folder, then calls the C library's own (dlsym(RTLD_NEXT)). Linux with
// glibc only.

#if defined(__linux__) && defined(__GLIBC__)
// Optimised builds may define open() inline (fortified): use the plain ones.
#undef _FORTIFY_SOURCE
#endif

#include "SlowDrive.h"

#include <QByteArray>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTemporaryDir>

#if defined(__linux__) && defined(__GLIBC__)

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Drive
{
    std::mutex lock;
    std::condition_variable changed;
    std::string folder;        // with no "/" at the end; "" for a normal drive
    int delayMs = 0;
    bool holding = false;
    int holdMaxMs = 0;
    std::vector<std::string> through;   // held: looks under these go on (letGo(folder))
    int held = 0;              // looks held right now
    int looks = 0;
    int looksOnMain = 0;
    std::string closingFolder;   // holdClosing(): "" for none
    int closingMaxMs = 0;
    int closingsHeld = 0;        // closings held right now
    std::string failingFolder;   // failReads(): "" for none
    long long failFrom = 0;
    long long failTo = -1;       // -1: to the end
    int readsFailed = 0;
    std::string stallingFolder;  // stallReads(): "" for none
    long long stallAt = 0;
    int stallMs = 0;
    int readsStalled = 0;
};

// Never destroyed: threads of the program may still make file calls as it
// ends.
Drive &drive()
{
    static Drive &d = *new Drive;
    return d;
}

std::atomic<bool> g_on{false};   // a folder is slow: look at the paths
std::atomic<bool> g_closingOn{false};   // closings under a folder wait (holdClosing())

std::atomic<bool> g_failingOn{false};   // reads under a folder fail (failReads())

std::atomic<bool> g_stallingOn{false};   // reads under a folder stall (stallReads())

// `path` is `folder` or under it (`folder` with no "/" at the end).
bool isUnder(const char *path, const std::string &folder)
{
    const size_t n = folder.size();
    return n > 0 && std::strncmp(path, folder.c_str(), n) == 0 && (path[n] == '/' || path[n] == '\0');
}

std::string cleanFolder(const QString &folder)
{
    QString clean = QDir::cleanPath(QFileInfo(folder).absoluteFilePath());
    while (clean.size() > 1 && clean.endsWith(QLatin1Char('/')))
        clean.chop(1);
    return clean.toStdString();
}

bool onMainThread()
{
    return long(syscall(SYS_gettid)) == long(getpid());
}

// Waits if `path` is under the slow folder.
void look(const char *path)
{
    if (!g_on.load(std::memory_order_acquire) || !path || path[0] != '/')
        return;
    Drive &d = drive();
    std::unique_lock<std::mutex> lock(d.lock);
    if (!isUnder(path, d.folder))
        return;
    ++d.looks;
    if (onMainThread())
        ++d.looksOnMain;
    const auto goesOn = [&d, path] {
        return !d.holding || std::any_of(d.through.cbegin(), d.through.cend(),
                                         [path](const std::string &folder) { return isUnder(path, folder); });
    };
    if (!goesOn()) {
        ++d.held;
        d.changed.notify_all();
        d.changed.wait_for(lock, std::chrono::milliseconds(d.holdMaxMs), goesOn);
        --d.held;
        return;
    }
    if (d.holding)
        return;
    const int ms = d.delayMs;
    lock.unlock();
    if (ms > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

template <typename F>
F real(const char *name)
{
    return reinterpret_cast<F>(dlsym(RTLD_NEXT, name));
}

// The path of the open file `fd`, as the system names it (no look at the
// drive); false for none.
bool pathOf(int fd, char (&path)[4096])
{
    static const auto readlinkReal = real<ssize_t (*)(const char *, char *, size_t)>("readlink");
    char link[64];
    std::snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    const ssize_t n = readlinkReal(link, path, sizeof path - 1);
    if (n <= 0)
        return false;
    path[n] = '\0';
    return true;
}

// Waits if `fd` is a file under the folder whose closings are held, and
// this isn't the main thread.
void closing(int fd)
{
    if (!g_closingOn.load(std::memory_order_acquire) || fd < 0 || onMainThread())
        return;
    char path[4096];
    if (!pathOf(fd, path))
        return;
    Drive &d = drive();
    std::unique_lock<std::mutex> lock(d.lock);
    if (!isUnder(path, d.closingFolder))
        return;
    ++d.closingsHeld;
    d.changed.notify_all();
    d.changed.wait_for(lock, std::chrono::milliseconds(d.closingMaxMs),
                       [&d] { return d.closingFolder.empty(); });
    --d.closingsHeld;
}

// How much of a read of `size` bytes of `fd`, from where it stands, the drive
// still gives (failReads()): -1 if the read fails.
ssize_t readable(int fd, size_t size)
{
    if (!g_failingOn.load(std::memory_order_acquire) || fd < 0)
        return ssize_t(size);
    char path[4096];
    if (!pathOf(fd, path))
        return ssize_t(size);
    Drive &d = drive();
    const std::lock_guard<std::mutex> lock(d.lock);
    if (!isUnder(path, d.failingFolder))
        return ssize_t(size);
    const long long at = lseek(fd, 0, SEEK_CUR);
    if (d.failTo >= 0 && at >= d.failTo)
        return ssize_t(size);
    const long long left = d.failFrom - at;
    if (left > 0)
        return ssize_t(std::min<long long>(left, (long long)size));
    ++d.readsFailed;
    return -1;
}

// How much of a read of `size` bytes of `fd`, from where it stands, the drive
// gives at once: up to where it stalls, or, after the wait there, all of it
// (stallReads()).
size_t readyToRead(int fd, size_t size)
{
    if (!g_stallingOn.load(std::memory_order_acquire) || fd < 0)
        return size;
    char path[4096];
    if (!pathOf(fd, path))
        return size;
    Drive &d = drive();
    std::unique_lock<std::mutex> lock(d.lock);
    if (!isUnder(path, d.stallingFolder))
        return size;
    const long long left = d.stallAt - lseek(fd, 0, SEEK_CUR);
    if (left > 0)
        return size_t(std::min<long long>(left, (long long)size));
    if (left == 0 && size > 0) {
        ++d.readsStalled;
        const int ms = d.stallMs;
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
    return size;
}

void start(const QString &folder)
{
    Drive &d = drive();
    d.folder = cleanFolder(folder);
    d.through.clear();
    d.looks = 0;
    d.looksOnMain = 0;
}

} // namespace

// The calls Qt (QFileInfo, QDirIterator, canonicalFilePath()), mpv and FFmpeg
// make to look at a path. Declared as the C library declares them.
extern "C" {

int statx(int dirfd, const char *path, int flags, unsigned int mask, struct statx *buf) noexcept
{
    static const auto f = real<int (*)(int, const char *, int, unsigned int, struct statx *)>("statx");
    look(path);
    return f(dirfd, path, flags, mask, buf);
}

int stat(const char *path, struct stat *buf) noexcept
{
    static const auto f = real<int (*)(const char *, struct stat *)>("stat");
    look(path);
    return f(path, buf);
}

int stat64(const char *path, struct stat64 *buf) noexcept
{
    static const auto f = real<int (*)(const char *, struct stat64 *)>("stat64");
    look(path);
    return f(path, buf);
}

int lstat(const char *path, struct stat *buf) noexcept
{
    static const auto f = real<int (*)(const char *, struct stat *)>("lstat");
    look(path);
    return f(path, buf);
}

int lstat64(const char *path, struct stat64 *buf) noexcept
{
    static const auto f = real<int (*)(const char *, struct stat64 *)>("lstat64");
    look(path);
    return f(path, buf);
}

int fstatat(int dirfd, const char *path, struct stat *buf, int flags) noexcept
{
    static const auto f = real<int (*)(int, const char *, struct stat *, int)>("fstatat");
    look(path);
    return f(dirfd, path, buf, flags);
}

int fstatat64(int dirfd, const char *path, struct stat64 *buf, int flags) noexcept
{
    static const auto f = real<int (*)(int, const char *, struct stat64 *, int)>("fstatat64");
    look(path);
    return f(dirfd, path, buf, flags);
}

int access(const char *path, int mode) noexcept
{
    static const auto f = real<int (*)(const char *, int)>("access");
    look(path);
    return f(path, mode);
}

int faccessat(int dirfd, const char *path, int mode, int flags) noexcept
{
    static const auto f = real<int (*)(int, const char *, int, int)>("faccessat");
    look(path);
    return f(dirfd, path, mode, flags);
}

char *realpath(const char *path, char *resolved) noexcept
{
    static const auto f = real<char *(*)(const char *, char *)>("realpath");
    look(path);
    return f(path, resolved);
}

ssize_t readlink(const char *path, char *buf, size_t size) noexcept
{
    static const auto f = real<ssize_t (*)(const char *, char *, size_t)>("readlink");
    look(path);
    return f(path, buf, size);
}

DIR *opendir(const char *path)
{
    static const auto f = real<DIR *(*)(const char *)>("opendir");
    look(path);
    return f(path);
}

int open(const char *path, int flags, ...)
{
    static const auto f = real<int (*)(const char *, int, ...)>("open");
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list args;
        va_start(args, flags);
        mode = mode_t(va_arg(args, int));
        va_end(args);
    }
    look(path);
    return f(path, flags, mode);
}

int open64(const char *path, int flags, ...)
{
    static const auto f = real<int (*)(const char *, int, ...)>("open64");
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list args;
        va_start(args, flags);
        mode = mode_t(va_arg(args, int));
        va_end(args);
    }
    look(path);
    return f(path, flags, mode);
}

// The same as libstdc++ was built with it, to list a folder.
int __openat_2(int dirfd, const char *path, int flags)
{
    static const auto f = real<int (*)(int, const char *, int)>("__openat_2");
    look(path);
    return f(dirfd, path, flags);
}

int openat(int dirfd, const char *path, int flags, ...)
{
    static const auto f = real<int (*)(int, const char *, int, ...)>("openat");
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list args;
        va_start(args, flags);
        mode = mode_t(va_arg(args, int));
        va_end(args);
    }
    look(path);
    return f(dirfd, path, flags, mode);
}

// Reading a file: readable() has it fail, or end where the drive does, and
// readyToRead() has it wait.
ssize_t read(int fd, void *buf, size_t size)
{
    static const auto f = real<ssize_t (*)(int, void *, size_t)>("read");
    const ssize_t given = readable(fd, readyToRead(fd, size));
    if (given < 0) {
        errno = EIO;
        return -1;
    }
    return f(fd, buf, size_t(given));
}

// Closing a file: closing() waits for it.
int close(int fd)
{
    static const auto f = real<int (*)(int)>("close");
    closing(fd);
    return f(fd);
}

int openat64(int dirfd, const char *path, int flags, ...)
{
    static const auto f = real<int (*)(int, const char *, int, ...)>("openat64");
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list args;
        va_start(args, flags);
        mode = mode_t(va_arg(args, int));
        va_end(args);
    }
    look(path);
    return f(dirfd, path, flags, mode);
}

} // extern "C"

namespace slowdrive {

bool available()
{
    // A look through Qt must be seen: else the program doesn't export the
    // calls above, and a test would pass without a slow drive.
    QTemporaryDir dir;
    if (!dir.isValid())
        return false;
    slowDown(dir.path(), 0);
    QFileInfo(dir.path() + QStringLiteral("/nothing.mkv")).exists();
    const bool seen = looks() > 0;
    reset();
    return seen;
}

void slowDown(const QString &folder, int ms)
{
    Drive &d = drive();
    {
        const std::lock_guard<std::mutex> lock(d.lock);
        start(folder);
        d.delayMs = ms;
        d.holding = false;
    }
    d.changed.notify_all();
    g_on.store(true, std::memory_order_release);
}

void hold(const QString &folder, int maxMs)
{
    Drive &d = drive();
    {
        const std::lock_guard<std::mutex> lock(d.lock);
        start(folder);
        d.delayMs = 0;
        d.holding = true;
        d.holdMaxMs = maxMs;
    }
    g_on.store(true, std::memory_order_release);
}

void letGo()
{
    Drive &d = drive();
    {
        const std::lock_guard<std::mutex> lock(d.lock);
        d.holding = false;
        d.delayMs = 0;
        d.closingFolder.clear();
        d.failingFolder.clear();
        d.stallingFolder.clear();
    }
    g_closingOn.store(false, std::memory_order_release);
    g_failingOn.store(false, std::memory_order_release);
    g_stallingOn.store(false, std::memory_order_release);
    d.changed.notify_all();
}

void letGo(const QString &folder)
{
    Drive &d = drive();
    {
        const std::lock_guard<std::mutex> lock(d.lock);
        d.through.push_back(cleanFolder(folder));
    }
    d.changed.notify_all();
}

void holdClosing(const QString &folder, int maxMs)
{
    // As the system names an open file (/proc/self/fd): links followed.
    // Read before the lock: it looks at the drive (look()).
    const QString canonical = QFileInfo(folder).canonicalFilePath();
    const std::string name = canonical.isEmpty() ? cleanFolder(folder) : canonical.toStdString();
    Drive &d = drive();
    {
        const std::lock_guard<std::mutex> lock(d.lock);
        d.closingFolder = name;
        d.closingMaxMs = maxMs;
    }
    g_closingOn.store(true, std::memory_order_release);
}

void failReads(const QString &folder, long long fromByte, long long toByte)
{
    const QString canonical = QFileInfo(folder).canonicalFilePath();   // as holdClosing()
    const std::string name = canonical.isEmpty() ? cleanFolder(folder) : canonical.toStdString();
    Drive &d = drive();
    {
        const std::lock_guard<std::mutex> lock(d.lock);
        d.failingFolder = name;
        d.failFrom = fromByte;
        d.failTo = toByte;
        d.readsFailed = 0;
    }
    g_failingOn.store(true, std::memory_order_release);
}

int readsFailed()
{
    Drive &d = drive();
    const std::lock_guard<std::mutex> lock(d.lock);
    return d.readsFailed;
}

void stallReads(const QString &folder, long long atByte, int ms)
{
    const QString canonical = QFileInfo(folder).canonicalFilePath();   // as holdClosing()
    const std::string name = canonical.isEmpty() ? cleanFolder(folder) : canonical.toStdString();
    Drive &d = drive();
    {
        const std::lock_guard<std::mutex> lock(d.lock);
        d.stallingFolder = name;
        d.stallAt = atByte;
        d.stallMs = ms;
        d.readsStalled = 0;
    }
    g_stallingOn.store(true, std::memory_order_release);
}

int readsStalled()
{
    Drive &d = drive();
    const std::lock_guard<std::mutex> lock(d.lock);
    return d.readsStalled;
}

bool closingHeld()
{
    Drive &d = drive();
    const std::lock_guard<std::mutex> lock(d.lock);
    return d.closingsHeld > 0;
}

bool waitUntilHeld(int ms)
{
    Drive &d = drive();
    std::unique_lock<std::mutex> lock(d.lock);
    return d.changed.wait_for(lock, std::chrono::milliseconds(ms), [&d] { return d.held > 0; });
}

int looks()
{
    Drive &d = drive();
    const std::lock_guard<std::mutex> lock(d.lock);
    return d.looks;
}

int looksOnMainThread()
{
    Drive &d = drive();
    const std::lock_guard<std::mutex> lock(d.lock);
    return d.looksOnMain;
}

void reset()
{
    letGo();
    g_on.store(false, std::memory_order_release);
    Drive &d = drive();
    const std::lock_guard<std::mutex> lock(d.lock);
    d.folder.clear();
}

} // namespace slowdrive

#else

namespace slowdrive {

bool available()
{
    return false;
}
void slowDown(const QString &, int) {}
void hold(const QString &, int) {}
void letGo() {}
void letGo(const QString &) {}
void holdClosing(const QString &, int) {}
void failReads(const QString &, long long, long long) {}
int readsFailed()
{
    return 0;
}
void stallReads(const QString &, long long, int) {}
int readsStalled()
{
    return 0;
}
bool closingHeld()
{
    return false;
}
bool waitUntilHeld(int)
{
    return false;
}
int looks()
{
    return 0;
}
int looksOnMainThread()
{
    return 0;
}
void reset() {}

} // namespace slowdrive

#endif
