// Forces the moment at which mpv's own log file stops the app for good
// (src/player/MpvLogFile.h), for tools/mpv_log_race.py. Linux only: loaded
// into the app with LD_PRELOAD.
//
// In the libmpv of Ubuntu 24.04 (0.37), a thread that logs a line while the
// log file's queue (100 lines) is full lets go of the queue's lock, then
// takes the log file's lock and waits to be told that the writer ("log",
// mpv's thread that writes the file) took a line, without looking at the
// queue again. If the writer empties the queue in between and waits for
// more, each waits for the other forever. On CI this happened once in many
// runs; here it happens each time:
//
//  1. The writer is slowed (2 ms a line), so the ~500 lines mpv logs as the
//     app's window makes its picture fill the queue.
//  2. The first time a thread goes to wait on a full queue, it is held
//     200 ms before it takes the log file's lock, while the writer, no
//     longer slowed, empties the queue and waits.
//
// mpv's queue isn't visible from here, so the library counts: a line is
// queued each time a thread other than the writer takes the log file's lock
// to wake it (once per line), and leaves when the writer flushes the file
// (once per line). The log file's lock is the one the writer waits with.
// An app that never asks mpv for its log file has no "log" thread: then
// this library changes nothing.

#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>

namespace {

constexpr int kQueueLines = 100;   // FILE_BUF in mpv's common/msg.c

std::atomic<pthread_mutex_t *> g_logFileLock{nullptr};
std::atomic<int> g_queued{0};
std::atomic<bool> g_slowWriter{true};
std::atomic<bool> g_held{false};

bool onWriter()
{
    char name[16] = {};
    return pthread_getname_np(pthread_self(), name, sizeof name) == 0 && std::strcmp(name, "log") == 0;
}

template<typename F>
F real(const char *name, const char *version = nullptr)
{
    void *f = version ? dlvsym(RTLD_NEXT, name, version) : nullptr;
    return reinterpret_cast<F>(f ? f : dlsym(RTLD_NEXT, name));
}

} // namespace

extern "C" {

int pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex)
{
    static const auto next = real<int (*)(pthread_cond_t *, pthread_mutex_t *)>("pthread_cond_wait", "GLIBC_2.3.2");
    if (!g_logFileLock.load() && onWriter()) {
        g_logFileLock = mutex;
        std::fprintf(stderr, "mpv_log_race: found mpv's log file writer\n");
    }
    return next(cond, mutex);
}

int pthread_mutex_lock(pthread_mutex_t *mutex)
{
    static const auto next = real<int (*)(pthread_mutex_t *)>("pthread_mutex_lock");
    if (mutex && mutex == g_logFileLock.load() && !onWriter()) {
        if (g_queued.load() >= kQueueLines) {
            // The queue is full: this thread goes to wait for the writer.
            if (!g_held.exchange(true)) {
                std::fprintf(stderr, "mpv_log_race: the queue is full; holding a thread 200 ms before it waits\n");
                g_slowWriter = false;
                usleep(200000);
            }
        } else {
            ++g_queued;
        }
    }
    return next(mutex);
}

int fflush(FILE *file)
{
    static const auto next = real<int (*)(FILE *)>("fflush");
    if (file && g_logFileLock.load() && onWriter()) {
        if (g_queued.load() > 0)
            --g_queued;
        if (g_slowWriter.load())
            usleep(2000);
    }
    return next(file);
}

} // extern "C"
