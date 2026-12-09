// A crash report that shows the thread that crashed (Linux test programs).
//
// Linked into every Qt Test program on Linux (tests/CMakeLists.txt). Nothing
// in a test calls it: it installs itself when the program loads and costs
// nothing until a test crashes.
//
// Why: Qt 6.4's own crash handler prints "Received signal", then starts
// `gdb --batch -ex "thread apply all bt"` while every other thread runs on.
// gdb takes a while to attach, so its dump shows where the main thread has
// got to by then (often the end of the test, or the program already gone:
// "process ... is a zombie"), not where the crash came from. A crash on one
// of mpv's or a thread pool's threads left no trace of its own stack.
//
// What it does instead, on SIGSEGV, SIGBUS, SIGILL, SIGFPE or SIGABRT in any
// thread (abort(), a failed assert, qFatal and Qt Test's own time-out all
// end in SIGABRT):
//   1. In the crashing thread itself, before anything else: prints the
//      signal, that thread's id and name, and its own stack (glibc's
//      backtrace(); frames as module(function+offset) or module(+offset)).
//   2. If gdb is installed: stops the whole program at once (SIGSTOP), so no
//      other thread runs on, and has gdb print the crashing thread's stack
//      again with names and lines, then every thread's. The program is let
//      go again afterwards. gdb gets 30 s at most (`timeout`; it takes about a
//      second), so the report ends well within ctest's 300 s, also after a
//      time-out of Qt Test's 240 s watchdog.
//      Not stopped when the program leads its own process group, as a
//      program run by hand from an interactive shell does: that shell's job
//      control would report it as "Stopped" and give the prompt back. (Under
//      ctest, a script or CI the program is in its parent's group.) There
//      the other threads run on while gdb starts, and a thread that calls
//      exit() meanwhile (also by returning from main) waits for the report.
//      A thread already past that point, or one that calls _exit(), can
//      still end the program first, under ctest too in the moment before
//      the stop: ctest then fails the test on the report's first line
//      (FAIL_REGULAR_EXPRESSION, tests/CMakeLists.txt).
//      Without gdb (GitHub's Ubuntu runner has none), addr2line names the
//      frames in the program's own file with function, file and line.
//   3. Ends the program with the same signal, as it would have ended without
//      this report (exit status and core dump, where enabled, unchanged).
//
// Inside QTest::qExec, Qt's handler still runs first and prints its
// "Received signal" line with the test function's name and time (before
// and after qExec, and in a test's child mode that never calls it, this
// report comes alone); QTEST_DISABLE_STACK_DUMP=1 (set here
// unless already set) keeps it from starting its own gdb, and it then hands
// the signal on to this handler, in the same thread.
//
// VP_CRASH_REPORT=0 turns this off (Qt's own handler alone, as before).
//
// Only async-signal-safe calls in the handler, bar backtrace() and
// backtrace_symbols_fd(), which glibc's own docs offer for exactly this use
// (the first backtrace() is made at start-up, so it loads nothing later).

#include <atomic>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>

#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

constexpr int kSignals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };

char gdbPath[PATH_MAX];
char timeoutPath[PATH_MAX];
char addr2linePath[PATH_MAX];
char exePath[PATH_MAX];        // this program's file, for addr2line
const void *exeBase = nullptr; // where it is loaded
int devNull = -1;         // /dev/null, opened at load for gdb's input
bool stopForGdb = true;   // false when the program leads its process group (see above)
std::atomic<bool> reporting { false };
std::atomic<pid_t> reportingThread { 0 };

void say(const char *text)
{
    size_t left = std::strlen(text);
    while (left > 0) {
        const ssize_t n = ::write(STDERR_FILENO, text, left);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return;
        text += n;
        left -= size_t(n);
    }
}

// Writes `value` in decimal (base 10) or hex (base 16) into `out`, which
// must hold 24 characters.
char *number(unsigned long long value, char *out, unsigned base = 10)
{
    char digits[24];
    int n = 0;
    do {
        digits[n++] = "0123456789abcdef"[value % base];
        value /= base;
    } while (value != 0 && n < 23);
    for (int i = 0; i < n; ++i)
        out[i] = digits[n - 1 - i];
    out[n] = '\0';
    return out;
}

const char *signalName(int sig)
{
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    }
    return "?";
}

// Appends to a fixed buffer, cutting what doesn't fit.
struct Text
{
    char data[512];
    size_t size = 0;
    Text &operator<<(const char *s)
    {
        while (*s && size + 1 < sizeof(data))
            data[size++] = *s++;
        data[size] = '\0';
        return *this;
    }
};

// Full path of `program` on PATH, or false.
bool findOnPath(const char *program, char (&out)[PATH_MAX])
{
    const char *path = std::getenv("PATH");
    if (!path || !*path)
        path = "/usr/bin:/bin";
    while (*path) {
        const char *end = std::strchr(path, ':');
        const size_t len = end ? size_t(end - path) : std::strlen(path);
        if (len > 0 && len + 1 + std::strlen(program) + 1 <= sizeof(out)) {
            std::memcpy(out, path, len);
            out[len] = '/';
            std::strcpy(out + len + 1, program);
            if (::access(out, X_OK) == 0)
                return true;
        }
        if (!end)
            break;
        path = end + 1;
    }
    out[0] = '\0';
    return false;
}

// Stops the whole program, has gdb print the crashing thread's stack and then
// every thread's, and lets the program go on. Runs in the crashing thread.
void gdbReport(pid_t pid, pid_t tid)
{
    char pidText[24], tidText[24];
    number(static_cast<unsigned long long>(pid), pidText);
    number(static_cast<unsigned long long>(tid), tidText);

    Text crashed;
    crashed << "python import gdb; [ (t.switch(), gdb.write('\\n--- gdb: thread "
            << tidText << ", the one that crashed ---\\n'), gdb.execute('bt'))"
            << " for t in gdb.selected_inferior().threads() if t.ptid[1] == " << tidText << " ]";

    const char *gdbArgs[] = {
        gdbPath, "--nx", "--batch", "-q",
        "-iex", "set debuginfod enabled off",
        "-iex", "set print thread-events off",
        "-p", pidText,
        "-ex", crashed.data,
        "-ex", "echo \\n--- gdb: every thread ---\\n",
        "-ex", "thread apply all bt",
        nullptr
    };
    // --foreground: gdb stays in the program's process group, so it is
    // never stopped for touching a terminal.
    const char *withTimeout[sizeof(gdbArgs) / sizeof(gdbArgs[0]) + 5] = {
        timeoutPath, "--foreground", "-k", "5", "30"
    };
    for (size_t i = 0; i < sizeof(gdbArgs) / sizeof(gdbArgs[0]); ++i)
        withTimeout[5 + i] = gdbArgs[i];
    const char *const *argv = timeoutPath[0] ? withTimeout : gdbArgs;

    // Ubuntu's Yama setting lets a program be debugged only by its own
    // parents; gdb here is a grandchild.
    ::prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);

    // _Fork(), not fork(): fork() runs the C library's fork handlers, which
    // take malloc's locks, and an abort over a broken heap may hold one.
    const pid_t helper = ::_Fork();
    if (helper == 0) {
        // Stop every thread of the program at once, the crashing one too
        // (it waits for this helper anyway).
        if (stopForGdb)
            ::kill(pid, SIGSTOP);
        const pid_t gdb = ::_Fork();
        if (gdb == 0) {
            // No open() here: tst_big_folder and tst_closing define their
            // own, which can take a lock that another thread held at fork.
            if (devNull >= 0)
                ::dup2(devNull, STDIN_FILENO);
            ::dup2(STDERR_FILENO, STDOUT_FILENO);
            sigset_t none;
            sigemptyset(&none);
            ::sigprocmask(SIG_SETMASK, &none, nullptr);
            // A second limit, which also holds where `timeout` is missing:
            // SIGALRM ends gdb, and its end lets the program go (detach).
            ::alarm(40);
            ::execv(argv[0], const_cast<char *const *>(argv));
            _exit(127);
        }
        if (gdb > 0) {
            int status = 0;
            while (::waitpid(gdb, &status, 0) < 0 && errno == EINTR) {
            }
        }
        if (stopForGdb)
            ::kill(pid, SIGCONT);
        _exit(0);
    }
    if (helper < 0) {
        say("(Could not start gdb: fork failed.)\n");
        return;
    }
    int status = 0;
    while (::waitpid(helper, &status, 0) < 0 && errno == EINTR) {
    }
}

// Ends the program with `sig`, as it would have ended without this report:
// the default action, delivered as soon as the handler returns (for a fault,
// in the faulting context, so a core dump points at the instruction).
void endWith(int sig)
{
    struct sigaction dfl;
    std::memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    ::sigaction(sig, &dfl, nullptr);
    ::raise(sig);
}

// Where gdb is missing (GitHub's Ubuntu runner has none): names the frames
// in this program's own file (the test and the app code linked into it,
// which have no exported names) with file and line, by addr2line, which
// comes with the compiler. Runs in a child; gives it 20 s at most.
void nameOwnFrames(void *const *frames, int count)
{
    if (!addr2linePath[0] || !exePath[0] || !exeBase)
        return;
    static char offsets[64][24];
    const char *argv[8 + 64] = { addr2linePath, "-C", "-f", "-i", "-p", "-e", exePath };
    int argc = 7;
    for (int i = 0; i < count && i < 64; ++i) {
        Dl_info where;
        if (::dladdr(frames[i], &where) == 0 || where.dli_fbase != exeBase)
            continue;
        // A return address points after its call: step back into it, as
        // gdb does, so the line is the call's own.
        const auto offset = reinterpret_cast<unsigned long long>(frames[i])
                - reinterpret_cast<unsigned long long>(exeBase) - (i > 0 ? 1 : 0);
        offsets[i][0] = '0';
        offsets[i][1] = 'x';
        number(offset, offsets[i] + 2, 16);
        argv[argc++] = offsets[i];
    }
    if (argc == 7)
        return;
    argv[argc] = nullptr;
    say("--- Those frames in this program, named by addr2line (innermost first) ---\n");
    const pid_t child = ::_Fork();
    if (child == 0) {
        if (devNull >= 0)
            ::dup2(devNull, STDIN_FILENO);
        ::dup2(STDERR_FILENO, STDOUT_FILENO);
        sigset_t none;
        sigemptyset(&none);
        ::sigprocmask(SIG_SETMASK, &none, nullptr);
        ::alarm(20);
        ::execv(argv[0], const_cast<char *const *>(argv));
        _exit(127);
    }
    if (child > 0) {
        int status = 0;
        while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
        }
    }
}

void onCrash(int sig, siginfo_t *info, void *)
{
    const pid_t tid = static_cast<pid_t>(::syscall(SYS_gettid));
    if (reporting.exchange(true)) {
        if (reportingThread == tid) {
            // The report itself crashed (an abort() in the unwinder, say):
            // end now, unblocking the signal so it is delivered at once.
            endWith(sig);
            sigset_t only;
            sigemptyset(&only);
            sigaddset(&only, sig);
            ::sigprocmask(SIG_UNBLOCK, &only, nullptr);
            return;
        }
        // A second thread that crashes meanwhile waits: the first one's
        // report ends the program.
        for (;;)
            ::pause();
    }
    reportingThread = tid;

    const pid_t pid = ::getpid();
    char name[17] = {};
    ::prctl(PR_GET_NAME, name, 0, 0, 0);
    // A fault the hardware reported (not a signal someone sent).
    const bool fault = sig != SIGABRT && info && info->si_code > 0;

    char buf[24];
    say("\n=== Crash report: signal ");
    say(number(static_cast<unsigned long long>(sig), buf));
    say(" (");
    say(signalName(sig));
    say(") in thread ");
    say(number(static_cast<unsigned long long>(tid), buf));
    say(" \"");
    say(name);
    say("\"");
    say(tid == pid ? ", the main thread" : " (not the main thread, which is ");
    if (tid != pid) {
        say(number(static_cast<unsigned long long>(pid), buf));
        say(")");
    }
    if (fault) {
        say(", address 0x");
        say(number(reinterpret_cast<unsigned long long>(info->si_addr), buf, 16));
    } else if (info && info->si_code <= 0 && info->si_pid != pid) {
        say(", sent by process ");
        say(number(static_cast<unsigned long long>(info->si_pid), buf));
        say(" (not a crash in this thread)");
    }
    say(" ===\n");
    if (std::strcmp(name, "QtTest Watchdog") == 0)
        say("(Qt Test's time-out: the test function took too long. Where it waited is in\n"
            " the main thread's stack, which gdb prints below where installed.)\n");
    say("--- Stack of the thread that crashed, taken in that thread ---\n");
    void *frames[64];
    const int count = ::backtrace(frames, 64);
    ::backtrace_symbols_fd(frames, count, STDERR_FILENO);

    if (gdbPath[0]) {
        gdbReport(pid, tid);
    } else {
        nameOwnFrames(frames, count);
        say("(No gdb on this machine: with gdb installed, this report also stops the\n"
            " program and shows every thread's stack. A module(+offset) frame above is\n"
            " named by `addr2line -Cfipe MODULE OFFSET` on the same build.)\n");
    }
    say("=== End of crash report ===\n");

    endWith(sig);   // blocked until this handler returns, then delivered
}

// Registered with atexit(): a thread that ends the program while another
// thread's report runs waits for the report, which then ends the program
// with the crash's signal.
void waitForReport()
{
    if (!reporting)
        return;
    if (reportingThread == static_cast<pid_t>(::syscall(SYS_gettid)))
        return;
    for (;;)
        ::pause();
}

struct Install
{
    Install()
    {
        if (const char *off = std::getenv("VP_CRASH_REPORT"); off && std::strcmp(off, "0") == 0)
            return;

        // Qt's own handler would start gdb first and let the threads run on.
        ::setenv("QTEST_DISABLE_STACK_DUMP", "1", 0);

        if (findOnPath("gdb", gdbPath)) {
            findOnPath("timeout", timeoutPath);
        } else if (findOnPath("addr2line", addr2linePath)) {
            const ssize_t n = ::readlink("/proc/self/exe", exePath, sizeof(exePath) - 1);
            exePath[n > 0 ? n : 0] = '\0';
            Dl_info self;
            if (::dladdr(reinterpret_cast<void *>(&onCrash), &self) != 0)
                exeBase = self.dli_fbase;
        }
        stopForGdb = ::getpgrp() != ::getpid();
        devNull = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        std::atexit(waitForReport);

        // Load what backtrace() needs (libgcc_s) now, not inside a crash.
        void *frame[1];
        ::backtrace(frame, 1);

        struct sigaction act;
        std::memset(&act, 0, sizeof(act));
        act.sa_sigaction = onCrash;
        act.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&act.sa_mask);
        for (int sig : kSignals)
            sigaddset(&act.sa_mask, sig);
        sigaddset(&act.sa_mask, SIGPIPE);   // stderr's reader gone: carry on
        for (int sig : kSignals) {
            // Leave a handler that is already there (a sanitizer's) alone.
            struct sigaction old;
            if (::sigaction(sig, nullptr, &old) != 0)
                continue;
            if ((old.sa_flags & SA_SIGINFO) || old.sa_handler != SIG_DFL)
                continue;
            ::sigaction(sig, &act, nullptr);
        }
    }
};

const Install install;

} // namespace
