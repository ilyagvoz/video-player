// A stand-in for a network share whose server went silent (switched off,
// gone from the network), for the tests of closing and quitting while a
// film plays from it (tests/tst_closing.cpp, tools/close_with_drive_silent.py).
// Linux only: loaded into a test or the app with LD_PRELOAD.
//
// On such a share a read that the computer's share client has sent waits
// for an answer until the client gives up: 20 s for smbnetfs on Linux,
// minutes elsewhere. Nobody can cancel it, mpv included. This library makes
// reads of one file behave so: from a given byte on, read() waits, and goes
// on only when the test says the server is back (or never).
//
//   VP_SILENT_FILE     the file (any path to it; matched by device and inode)
//   VP_SILENT_AFTER    the byte from which reads wait (default 0)
//   VP_SILENT_MARKER   a file created when the first read starts to wait, so
//                      a test knows the reader is stuck now
//   VP_SILENT_RELEASE  a file whose existence lets waiting reads and looks
//                      go on (the server answers again); unset: they wait
//                      for ever. It may lie in the VP_SILENT_LOOKS folder:
//                      this library's own look for it never waits
//   VP_SILENT_THREAD   only reads from threads whose name has this in it
//                      wait (e.g. "pooled": Qt's thread pool, where the app
//                      counts a file's length); unset: every thread's
//   VP_SILENT_LOOKS    a folder (an absolute path): looks at a path under it
//                      (stat() and its kin, access()) wait too, from the
//                      threads VP_SILENT_THREAD names (e.g. "look:failed":
//                      the player's look at why a file failed to open,
//                      src/player/DiskLooks.h), as the reads do; unset:
//                      looks answer at once
//
// Reads before that byte are cut at it, so the reader gets everything up to
// there, then waits. Nothing else changes: other files, stat(), open() and
// seeks answer as before. Looked at on each read: a test may set, or
// change, VP_SILENT_FILE on itself before it opens the file.
//
// Covers read(), the C library's checked read (__read_chk, which libmpv and
// other programs built with _FORTIFY_SOURCE call in its place), pread() and
// pread64(): what mpv's file reading and Qt's QFile use on Linux. The file
// can't be mapped into memory (mmap() fails with ENODEV, as on a share
// client that can't map files), so a reader that maps files, as the app's
// length counts do, reads it instead, and waits as any reader does.

#include <dlfcn.h>
#include <pthread.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace {

// The file set now, as VP_SILENT_FILE named it when last looked at.
std::mutex g_lock;
std::string g_path;
bool g_found = false;
dev_t g_dev = 0;
ino_t g_ino = 0;
off_t g_after = 0;
bool g_announced = false;

using ReadFn = ssize_t (*)(int, void *, size_t);
using PreadFn = ssize_t (*)(int, void *, size_t, off_t);

ReadFn realRead()
{
    static ReadFn fn = reinterpret_cast<ReadFn>(dlsym(RTLD_NEXT, "read"));
    return fn;
}

PreadFn realPread()
{
    static PreadFn fn = reinterpret_cast<PreadFn>(dlsym(RTLD_NEXT, "pread"));
    return fn;
}

PreadFn realPread64()
{
    static PreadFn fn = reinterpret_cast<PreadFn>(dlsym(RTLD_NEXT, "pread64"));
    return fn;
}

// The C library's own `name`, past this library's.
template <typename F>
F realFn(const char *name)
{
    return reinterpret_cast<F>(dlsym(RTLD_NEXT, name));
}

// Whether this thread's reads and looks wait (VP_SILENT_THREAD).
bool onSilentThread()
{
    if (const char *only = std::getenv("VP_SILENT_THREAD"); only && *only) {
        char name[64] = {};
        if (pthread_getname_np(pthread_self(), name, sizeof name) != 0 || !std::strstr(name, only))
            return false;
    }
    return true;
}

// Whether `fd` is the silent file. VP_SILENT_FILE is looked at each time,
// so a test can set it, or another file, before each case; `after` is set
// to its byte from which reads wait.
bool isSilent(int fd, off_t *after)
{
    const char *path = std::getenv("VP_SILENT_FILE");
    if (!path || !*path)
        return false;
    dev_t dev;
    ino_t ino;
    {
        const std::lock_guard<std::mutex> lock(g_lock);
        if (g_path != path) {
            // The C library's own: this library's stat() may wait
            // (VP_SILENT_LOOKS), and take g_lock, held here.
            static const auto realStat = realFn<int (*)(const char *, struct stat *)>("stat");
            struct stat st;
            g_found = realStat(path, &st) == 0;
            if (!g_found)
                return false;   // looked at again next time
            g_path = path;
            g_dev = st.st_dev;
            g_ino = st.st_ino;
            const char *from = std::getenv("VP_SILENT_AFTER");
            g_after = from ? off_t(std::strtoll(from, nullptr, 10)) : 0;
            g_announced = false;
        }
        if (!g_found)
            return false;
        *after = g_after;
        dev = g_dev;   // read under the lock: another thread may change them
        ino = g_ino;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_dev != dev || st.st_ino != ino)
        return false;
    return onSilentThread();
}

bool released()
{
    // The C library's own: this library's access() waits for a path under
    // VP_SILENT_LOOKS, by asking released(), which would ask again, and
    // again, until the stack runs out, were the file in that folder
    // (tools/silent_release_probe.cpp).
    static const auto realAccess = realFn<int (*)(const char *, int)>("access");
    const char *path = std::getenv("VP_SILENT_RELEASE");
    return path && *path && realAccess(path, F_OK) == 0;
}

// The server doesn't answer: wait until it does (released()), or for ever.
// `what` waits now, said once.
void waitForServer(const std::string &what)
{
    bool first;
    {
        const std::lock_guard<std::mutex> lock(g_lock);
        first = !g_announced;
        g_announced = true;
    }
    if (first) {
        std::fprintf(stderr, "silent-drive: %s now wait (the server went silent)\n", what.c_str());
        if (const char *marker = std::getenv("VP_SILENT_MARKER"); marker && *marker) {
            const int fd = open(marker, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (fd >= 0)
                close(fd);
        }
    }
    const timespec step{0, 20 * 1000 * 1000};
    while (!released())
        nanosleep(&step, nullptr);
}

// How much of `n` bytes at `pos` may be read now; waits first if none may.
size_t allowed(off_t pos, size_t n, off_t after)
{
    if (pos >= after) {
        waitForServer("reads past byte " + std::to_string(static_cast<long long>(after)));
        return n;
    }
    if (pos + off_t(n) > after && !released())
        return size_t(after - pos);
    return n;
}

ssize_t silentRead(int fd, void *buf, size_t n)
{
    off_t after;
    if (n > 0 && isSilent(fd, &after)) {
        const off_t pos = lseek(fd, 0, SEEK_CUR);
        if (pos >= 0)
            n = allowed(pos, n, after);
    }
    return realRead()(fd, buf, n);
}

// A look at `path` (stat() and its kin): waits if it is under the folder
// VP_SILENT_LOOKS names, on a thread VP_SILENT_THREAD names.
void silentLook(const char *path)
{
    const char *folder = std::getenv("VP_SILENT_LOOKS");
    if (!folder || !*folder || !path || path[0] != '/')
        return;
    size_t n = std::strlen(folder);
    while (n > 1 && folder[n - 1] == '/')
        --n;
    if (std::strncmp(path, folder, n) != 0 || (path[n] != '/' && path[n] != '\0'))
        return;
    if (!onSilentThread())
        return;
    waitForServer(std::string("looks under ") + folder);
}

} // namespace

extern "C" {

ssize_t read(int fd, void *buf, size_t n)
{
    return silentRead(fd, buf, n);
}

ssize_t __read_chk(int fd, void *buf, size_t n, size_t buflen)
{
    if (n > buflen)
        std::abort();   // what the C library's own check does
    return silentRead(fd, buf, n);
}

ssize_t pread(int fd, void *buf, size_t n, off_t pos)
{
    off_t after;
    if (n > 0 && isSilent(fd, &after))
        n = allowed(pos, n, after);
    return realPread()(fd, buf, n, pos);
}

ssize_t pread64(int fd, void *buf, size_t n, off_t pos)
{
    off_t after;
    if (n > 0 && isSilent(fd, &after))
        n = allowed(pos, n, after);
    return realPread64()(fd, buf, n, pos);
}

void *mmap(void *addr, size_t n, int prot, int flags, int fd, off_t pos)
{
    off_t after;
    if (fd >= 0 && isSilent(fd, &after)) {
        errno = ENODEV;
        return MAP_FAILED;
    }
    using MmapFn = void *(*)(void *, size_t, int, int, int, off_t);
    static MmapFn real = reinterpret_cast<MmapFn>(dlsym(RTLD_NEXT, "mmap"));
    return real(addr, n, prot, flags, fd, pos);
}

void *mmap64(void *addr, size_t n, int prot, int flags, int fd, off_t pos)
{
    return mmap(addr, n, prot, flags, fd, pos);
}

// The looks (VP_SILENT_LOOKS): what Qt's QFileInfo and the C library's own
// calls use on Linux to look at a path. Declared as the C library declares
// them.

int statx(int dirfd, const char *path, int flags, unsigned int mask, struct statx *buf) noexcept
{
    static const auto f = realFn<int (*)(int, const char *, int, unsigned int, struct statx *)>("statx");
    silentLook(path);
    return f(dirfd, path, flags, mask, buf);
}

int stat(const char *path, struct stat *buf) noexcept
{
    static const auto f = realFn<int (*)(const char *, struct stat *)>("stat");
    silentLook(path);
    return f(path, buf);
}

int stat64(const char *path, struct stat64 *buf) noexcept
{
    static const auto f = realFn<int (*)(const char *, struct stat64 *)>("stat64");
    silentLook(path);
    return f(path, buf);
}

int lstat(const char *path, struct stat *buf) noexcept
{
    static const auto f = realFn<int (*)(const char *, struct stat *)>("lstat");
    silentLook(path);
    return f(path, buf);
}

int lstat64(const char *path, struct stat64 *buf) noexcept
{
    static const auto f = realFn<int (*)(const char *, struct stat64 *)>("lstat64");
    silentLook(path);
    return f(path, buf);
}

int fstatat(int dirfd, const char *path, struct stat *buf, int flags) noexcept
{
    static const auto f = realFn<int (*)(int, const char *, struct stat *, int)>("fstatat");
    silentLook(path);
    return f(dirfd, path, buf, flags);
}

int fstatat64(int dirfd, const char *path, struct stat64 *buf, int flags) noexcept
{
    static const auto f = realFn<int (*)(int, const char *, struct stat64 *, int)>("fstatat64");
    silentLook(path);
    return f(dirfd, path, buf, flags);
}

int access(const char *path, int mode) noexcept
{
    static const auto f = realFn<int (*)(const char *, int)>("access");
    silentLook(path);
    return f(path, mode);
}

int faccessat(int dirfd, const char *path, int mode, int flags) noexcept
{
    static const auto f = realFn<int (*)(int, const char *, int, int)>("faccessat");
    silentLook(path);
    return f(dirfd, path, mode, flags);
}

} // extern "C"
