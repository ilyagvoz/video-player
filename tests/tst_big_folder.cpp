// Opening a big folder: 2,000 files in subfolders, with the other things
// such folders hold (tests/BigFolder.h). Times how long it takes until the
// list shows and the first file plays, and how long the window stops
// answering meanwhile and for half a second after the reading ends. Holds
// each open and drop to the owner's bar: the first file plays within 2 s,
// and the window never stops answering for more than 0.25 s at a time (it
// takes about 0.1 s and 0.08 s here).
//
// A few files on a network drive that is slow to answer (SlowDrive.h, Linux)
// are held to the same kind of bar: the window never waits for the drive
// more than a moment (kNetworkStallMs, kNetworkBusyMs), and they join the
// list in the order they were opened once it answers.
//
// Needs a display and OpenGL (opt-in: -DVP_UI_TESTS=ON; on Linux run it
// under xvfb-run). Sound goes nowhere (ao=null). Set VP_BIG_FOLDER_REPORT=1
// to print the times.

#include "DragPoint.h"
#include "OwnSettings.h"
#include "BigFolder.h"
#include "DiskSyncs.h"
#include "HoldMpv.h"
#include "LoadsSince.h"
#include "ShortWindow.h"
#include "Skip.h"
#include "SlowDrive.h"
#include "ThreadStall.h"

#include "playlist/MediaFiles.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/Playlist.h"
#include "ui/ControlBar.h"
#include "ui/EmptyState.h"
#include "ui/MainWindow.h"
#include "ui/PlaylistPanel.h"
#include "ui/WindowSizer.h"

#include <QApplication>
#include <QCursor>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLabel>
#include <QMimeData>
#include <QPointer>
#include <QScopeGuard>
#include <QSet>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QTest>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <signal.h>
#include <link.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#endif
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <sddl.h>
#endif

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);

/// While it lives, nobody may list what is in `folder`.
class LockedFolder
{
public:
    explicit LockedFolder(const QString &folder)
        : m_folder(folder)
#ifdef Q_OS_WIN
        // Kept open, so that the rights can be given back through it.
        , m_open(CreateFileW(QDir::toNativeSeparators(folder).toStdWString().c_str(), WRITE_DAC,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS, nullptr))
#endif
        , m_isSet(letList(false))
    {
    }
    ~LockedFolder()
    {
        letList(true);
#ifdef Q_OS_WIN
        if (m_open != INVALID_HANDLE_VALUE)
            CloseHandle(m_open);
#endif
    }
    Q_DISABLE_COPY(LockedFolder)

    /// The system took the change. (An administrator may still get in.)
    bool isSet() const { return m_isSet; }

private:
    bool letList(bool let)
    {
#ifdef Q_OS_WIN
        // By the folder's own list of rights: QFile::setPermissions() knows
        // only the read-only mark there, and answers no when asked to take
        // all rights away (qtbase's qfilesystemengine_win.cpp). In the list,
        // WD is everyone, FA every right, and 0x1 the right to list.
        const wchar_t *rights = let ? L"D:(A;OICI;FA;;;WD)" : L"D:(D;;0x1;;;WD)(A;OICI;FA;;;WD)";
        PSECURITY_DESCRIPTOR made = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(rights, SDDL_REVISION_1, &made, nullptr))
            return false;
        const bool set = SetKernelObjectSecurity(m_open, DACL_SECURITY_INFORMATION, made);
        LocalFree(made);
        return set;
#else
        return QFile::setPermissions(m_folder, let ? QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                                   : QFile::Permissions());
#endif
    }

    const QString m_folder;
#ifdef Q_OS_WIN
    const HANDLE m_open;
#endif
    const bool m_isSet;
};

/// Lets the window run until it has read mpv's report that `path` loaded.
/// Before a Clear that Undo will take back: then no late report of this
/// load can come after the Clear and pass for the load Undo asks for.
bool untilLoaded(MpvPlayer &player, const QString &path, int ms = 10000)
{
    return QTest::qWaitFor([&] { return !player.isIdle() && holdmpv::sameFile(player.currentFile(), path); }, ms);
}

/// After Undo: true once the first file the player reports loaded since
/// `loaded` started is `path`. The player's currentFile() can't tell this
/// alone: it keeps the last file's name after a stop, so an Undo that
/// loads nothing again leaves the right name there.
bool loadedFirst(QSignalSpy &loaded, const QString &path, int ms = 10000)
{
    if (!QTest::qWaitFor([&] { return !loaded.isEmpty(); }, ms)) {
        qWarning("No file loaded again; expected %s", qPrintable(path));
        return false;
    }
    const QString first = loaded.first().first().toString();
    if (!holdmpv::sameFile(first, path)) {
        qWarning("First file loaded again: %s; expected %s", qPrintable(first), qPrintable(path));
        return false;
    }
    return true;
}

/// Longest time the event loop went without running, while it is watched.
///
/// On Linux, the time the window's thread was ready to run but waited for
/// a CPU (the kernel's run-queue wait, /proc/thread-self/schedstat) is left
/// out: on a busy machine the scheduler alone can hold a thread back for
/// 200 ms or more, which is the machine, not the app. What is left is the
/// thread's own work and the time it was blocked: reading a folder on the
/// window's thread, or waiting for one to be read, still counts in full.
/// Elsewhere (no schedstat) the plain wall-clock time is used.
///
/// On Linux it also keeps the longest single wait of the window's thread
/// (longestWait()): the longest time it sat blocked at a stretch, neither
/// working nor waiting for a CPU. Waiting for a slow drive is one such wait,
/// as long as the drive takes to answer. The window's other waits are short
/// ones on its helpers (mpv, the X server): a few ms each. They add up in
/// longest(), but not in longestWait(). The software OpenGL of the tests
/// draws on the window's thread (initTestCase()), so drawing is the
/// window's own work, counted in full, and not a wait for the driver's own
/// threads, which on a busy machine wait for a CPU themselves.
///
/// longestOwnWork() tells how much of longest() the thread ran on a CPU: a
/// failure says whether the window worked or waited. longestBlockedSaid()
/// says what it waited on: the system call it sat in (a lock, a socket, a
/// sync to disk: Call), and whose code made it wait, found by a scan of
/// its stack (libxcb for the X server's answers, libmpv, the graphics
/// driver, the app's own code). Locally, beside the whole suite, the
/// big-folder cases' waits were the X server's answers, while the X server
/// itself waited for a CPU; the slow-drive cases' were the app's designed
/// 0.1 s wait for the drive.
///
/// With leaveOutComposing(), the time the window spends putting its
/// picture together with the tests' software OpenGL is left out too, like
/// the waits for a CPU: from QOpenGLWidget::aboutToCompose() to
/// frameSwapped(), Mesa's llvmpipe draws the whole window (its widgets and
/// the video) on the CPU, about 8-10 ms a time for a 960 x 600 window on an
/// idle machine, and hands the picture to the X server. A graphics card does
/// that in a moment. On a busy machine that drawing slows down most of all
/// (it reads and writes the whole window, against every other program's
/// memory traffic): a stall of 0.1 s waiting for a slow drive, by design,
/// and some 30 ms of the window's own work on an idle machine came to 154 ms
/// of "own work" on GitHub once, and failed the bar for the drive (256 ms).
/// Everything else the window does still counts: the app's own handlers,
/// waiting for a drive, a folder or a lock, and painting its widgets
/// (QPainter, before the composing starts).
///
/// The meter times the composing by its own slots on the video's
/// aboutToCompose() and frameSwapped(), so it must be their only receiver.
/// A slot of the app's on frameSwapped() runs before the meter's, as the app
/// connects first: its work would land inside the time left out, and a
/// 300 ms freeze there would pass unseen. So would one on aboutToCompose()
/// connected after the meter's. composingShared() says when either has
/// another receiver (looked at on every tick, and as each composing starts:
/// a single-shot slot connected after the meter's and fired by an immediate
/// repaint() is gone before the next tick, but still connected while the
/// meter's own slot runs), and the checks fail then: time such a slot some
/// other way before giving the app one.
class StallMeter : public QObject
{
public:
    StallMeter()
    {
        m_timer.setInterval(2);
        connect(&m_timer, &QTimer::timeout, this, [this] { tick(); });
    }
    ~StallMeter() override { stopWatching(); }
    void start()
    {
        m_longest = 0;
        m_longestOwnWork = -1;
        m_longestWall = 0;
        m_longestComposing = 0;
        m_longestBlocked = Blocked();
        m_clock.start();
        m_last = 0;
        m_lastWaitNs = runQueueWaitNs(&m_lastCpuNs);
        m_composing = false;
        m_composedNs = 0;
        m_composedCpuNs = 0;
        m_lastComposedNs = 0;
        m_lastComposedCpuNs = 0;
        m_timer.start();
        startWatching();
        m_lastBlocked = blockedSoFar();   // once watching (m_onDiskNs)
    }
    /// Leaves out the time `video`'s window spends composing its picture
    /// with the software OpenGL of the tests (see the class's note). Only
    /// where the run-queue waits can be told apart (Linux): elsewhere the
    /// meter stays as it was.
    void leaveOutComposing(QOpenGLWidget *video)
    {
        if (runQueueWaitNs() < 0)
            return;
        connect(video, &QOpenGLWidget::aboutToCompose, this, [this] {
            // First, before any later slot of this signal runs (and a
            // single-shot one disconnects itself): see the class's note.
            lookForOtherReceivers();
            if (m_composing)
                return;
            m_composing = true;
            m_composeStartNs = m_clock.nsecsElapsed();
            m_composeStartWaitNs = runQueueWaitNs(&m_composeStartCpuNs);
        });
        m_video = video;
        connect(video, &QOpenGLWidget::frameSwapped, this, [this] {
            if (!m_composing)
                return;
            m_composing = false;
            qint64 cpuNs = -1;
            const qint64 waitNs = runQueueWaitNs(&cpuNs);
            const qint64 wallNs = m_clock.nsecsElapsed() - m_composeStartNs;
            // Its waits for a CPU are left out already (tick()).
            m_composedNs += std::max<qint64>(0, wallNs - (waitNs - m_composeStartWaitNs));
            if (cpuNs >= 0 && m_composeStartCpuNs >= 0)
                m_composedCpuNs += cpuNs - m_composeStartCpuNs;
        });
        lookForOtherReceivers();
    }
    /// Counts the time since the last tick too (a call that has just
    /// returned without letting the loop run).
    void tick()
    {
        lookForOtherReceivers();
        const qint64 now = m_clock.elapsed();
        const qint64 wall = now - m_last;
        qint64 own = wall;
        qint64 cpuNs = -1;
        const qint64 waitNs = runQueueWaitNs(&cpuNs);
        const qint64 composed = (m_composedNs - m_lastComposedNs) / 1000000;
        const qint64 composedCpu = (m_composedCpuNs - m_lastComposedCpuNs) / 1000000;
        if (waitNs >= 0 && m_lastWaitNs >= 0)
            own = std::max<qint64>(0, wall - (waitNs - m_lastWaitNs) / 1000000 - composed);
        const Blocked blocked = blockedSoFar();
        if (own > m_longest) {
            m_longest = own;
            m_longestOwnWork = cpuNs >= 0 && m_lastCpuNs >= 0
                                   ? std::max<qint64>(0, (cpuNs - m_lastCpuNs) / 1000000 - composedCpu)
                                   : -1;
            m_longestComposing = composed;
            m_longestBlocked = blocked.since(m_lastBlocked);
        }
        m_lastBlocked = blocked;
        m_longestWall = std::max(m_longestWall, wall);
        m_last = now;
        m_lastWaitNs = waitNs;
        m_lastCpuNs = cpuNs;
        m_lastComposedNs = m_composedNs;
        m_lastComposedCpuNs = m_composedCpuNs;
    }
    /// The longest stall, waits for a CPU left out where they can be told.
    qint64 longest() const { return m_longest; }
    /// The calling thread's waits for a CPU so far, in ns, or -1 where they
    /// can't be told (not Linux); and in `onCpuNs`, its time on one.
    static qint64 threadWaitsForACpuNs(qint64 *onCpuNs = nullptr) { return runQueueWaitNs(onCpuNs); }
    /// The CPU time all of this process's threads have used so far, in ns,
    /// or -1 where it isn't read (where the waits can't be told either).
    static qint64 processCpuNs()
    {
#ifdef Q_OS_LINUX
        timespec ts{};
        if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0)
            return qint64(ts.tv_sec) * 1000000000 + ts.tv_nsec;
#endif
        return -1;
    }
    /// The time the window's thread ran on a CPU during that stall (its own
    /// work; the rest it was blocked), or -1 where that can't be told.
    qint64 longestOwnWork() const { return m_longestOwnWork; }
    /// The same, as the wall clock saw it.
    qint64 longestWall() const { return m_longestWall; }
    /// The software OpenGL's composing left out of longest(), in ms
    /// (leaveOutComposing()).
    qint64 longestComposing() const { return m_longestComposing; }
    /// What the window's thread was blocked on in the longest stall, as far
    /// as the kernel tells (Linux; else "", like any part it can't tell):
    /// for a failure to say. Nothing here is left out of longest().
    QString longestBlockedSaid() const { return m_longestBlocked.said(); }
    /// What the window's thread waited in, when blocked: the system call it
    /// sat in, as /proc/<tid>/syscall tells (Linux), by kind.
    enum class Call {
        Lock,       // futex: a lock or another thread of the app's (mpv, a helper)
        Socket,     // poll or read on a socket: the X server's answers
        Wakeup,     // poll or read on a pipe or an event of the app's own
        Sync,       // fsync, fdatasync and the like: the disk writing what is pending
        File,       // open, stat, read of a file: the disk or a drive
        Sleep,      // nanosleep
        Fault,      // blocked outside a call: a page read in for it (a major fault)
        Other,      // any other call
    };
    static constexpr int kCalls = int(Call::Other) + 1;
    /// How long the window's thread was blocked in `call` in the longest
    /// stall, in ms, or -1 where that can't be told (not Linux).
    qint64 longestBlockedIn(Call call) const { return m_longestBlocked.inCallMs[std::size_t(call)]; }
    /// How long it was blocked for the library whose file name starts with
    /// `library` (as "libxcb"), in the longest stall, in ms, or -1.
    qint64 longestBlockedFor(const QByteArray &library) const
    {
        const Blocked &b = m_longestBlocked;
        if (!b.modules || b.fromMs.size() != qsizetype(b.modules->size()) + 1)
            return -1;
        qint64 ms = 0;
        for (std::size_t i = 0; i < b.modules->size(); ++i) {
            if ((*b.modules)[i].startsWith(library))
                ms += b.fromMs[qsizetype(i)];
        }
        return ms;
    }
    /// The window's thread's longest single wait, in ms, or -1 where it
    /// can't be watched (not Linux). Read it after stop().
    qint64 longestWait() const { return m_watched ? m_longestWaitNs / 1000000 : -1; }
    /// Empty while the meter is the only receiver of the video's
    /// aboutToCompose() and frameSwapped() (see the class's note); else
    /// what it found, for a failure to say.
    QString composingShared() const { return m_composingShared; }
    void stop()
    {
        m_timer.stop();
        stopWatching();
        lookForOtherReceivers();
    }

private:
    /// QObject::receivers() is protected; a pointer to it taken through a
    /// class of the test's own calls it on any object.
    struct Receivers : QObject
    {
        static int of(const QObject *object, const char *signal)
        {
            return (object->*(&Receivers::receivers))(signal);
        }
    };

    void lookForOtherReceivers()
    {
        if (!m_video || !m_composingShared.isEmpty())
            return;
        const int about = Receivers::of(m_video, SIGNAL(aboutToCompose()));
        const int swapped = Receivers::of(m_video, SIGNAL(frameSwapped()));
        if (about != 1 || swapped != 1)
            m_composingShared = QStringLiteral("the video's aboutToCompose() has %1 receivers and its "
                                               "frameSwapped() %2, the stall meter's own included: the "
                                               "meter must be the only one of each, or work in another "
                                               "slot hides in the composing it leaves out")
                                    .arg(about).arg(swapped);
    }

    /// Nanoseconds this thread has spent ready to run but waiting for a
    /// CPU, or -1 where that can't be read; and in `onCpuNs`, those it has
    /// run on one (-1 likewise).
    static qint64 runQueueWaitNs(qint64 *onCpuNs = nullptr)
    {
        const threadstall::Times times = threadstall::now();
        if (onCpuNs)
            *onCpuNs = times.onCpuNs;
        return times.waitingNs;
    }

#ifdef Q_OS_LINUX
    /// The window's thread as the kernel sees it now: blocked (asleep or
    /// waiting for the disk), and the time it has run on a CPU.
    struct Seen
    {
        bool blocked = false;
        bool onDisk = false;   // waiting for the disk (D): a read, a sync, a page of code
        long long onCpuNs = -1;
    };
    static bool readSeen(int statFd, int schedFd, Seen &seen)
    {
        char buf[1024];
        ssize_t n = ::pread(statFd, buf, sizeof buf - 1, 0);
        if (n <= 0)
            return false;
        buf[n] = '\0';
        // "tid (name) S ...": the state follows the name's last ')'.
        const char *close = std::strrchr(buf, ')');
        if (!close || close[1] != ' ' || close[2] == '\0')
            return false;
        seen.blocked = close[2] == 'S' || close[2] == 'D';
        seen.onDisk = close[2] == 'D';
        n = ::pread(schedFd, buf, sizeof buf - 1, 0);
        if (n <= 0)
            return false;
        buf[n] = '\0';
        return std::sscanf(buf, "%lld", &seen.onCpuNs) == 1;
    }

    /// What an open file descriptor of this process is: a socket, a pipe
    /// or event of the app's own, or a file.
    static Call fdKind(long long fd)
    {
        if (fd < 0)
            return Call::Other;
        char path[64];
        char target[64];
        std::snprintf(path, sizeof path, "/proc/self/fd/%lld", fd);
        const ssize_t n = ::readlink(path, target, sizeof target - 1);
        if (n <= 0)
            return Call::Other;
        target[n] = '\0';
        if (std::strncmp(target, "socket:", 7) == 0)
            return Call::Socket;
        if (std::strncmp(target, "pipe:", 5) == 0 || std::strncmp(target, "anon_inode:", 11) == 0)
            return Call::Wakeup;
        return Call::File;
    }

    /// The call a blocked thread sits in (its /proc/<tid>/syscall), by
    /// kind; `number` is the call's number, or -1 outside a call. A poll on
    /// several descriptors counts as on a socket if any of them is one: the
    /// window's thread polls the X server's socket with its own wakeup.
    static Call callKind(int syscallFd, long long &number, quintptr &sp)
    {
        number = -1;
        sp = 0;
        char buf[256];
        const ssize_t n = ::pread(syscallFd, buf, sizeof buf - 1, 0);
        if (n <= 0)
            return Call::Other;
        buf[n] = '\0';
        if (std::strncmp(buf, "running", 7) == 0)
            return Call::Other;
        unsigned long long a[6] = {};
        unsigned long long stack = 0;
        const int got = std::sscanf(buf, "%lld %llx %llx %llx %llx %llx %llx %llx", &number, &a[0], &a[1], &a[2],
                                    &a[3], &a[4], &a[5], &stack);
        if (got < 1)
            return Call::Other;
        if (number < 0) {
            if (got >= 2)
                sp = quintptr(a[0]);   // "-1 sp pc"
            return Call::Fault;
        }
        if (got == 8)
            sp = quintptr(stack);
        switch (number) {
        case SYS_futex:
#ifdef SYS_futex_waitv
        case SYS_futex_waitv:
#endif
            return Call::Lock;
        case SYS_fsync:
        case SYS_fdatasync:
        case SYS_sync:
        case SYS_syncfs:
        case SYS_sync_file_range:
        case SYS_msync:
            return Call::Sync;
        case SYS_nanosleep:
        case SYS_clock_nanosleep:
            return Call::Sleep;
        case SYS_read:
        case SYS_pread64:
        case SYS_readv:
        case SYS_write:
        case SYS_writev:
        case SYS_recvfrom:
        case SYS_recvmsg:
        case SYS_sendto:
        case SYS_sendmsg:
            return fdKind((long long)a[0]);
        case SYS_openat:
        case SYS_newfstatat:
        case SYS_statx:
        case SYS_getdents64:
        case SYS_fstat:
        case SYS_readlinkat:
        case SYS_faccessat:
#ifdef SYS_open
        case SYS_open:
        case SYS_stat:
        case SYS_lstat:
        case SYS_access:
        case SYS_readlink:
#endif
            return Call::File;
#ifdef SYS_poll
        case SYS_poll:
#endif
        case SYS_ppoll: {
            // The descriptors, read from this process's own memory: the
            // call's array stays put while the thread sits in it, and if
            // it has just returned, the read fails or finds others.
            pollfd fds[16];
            const std::size_t count = std::min<std::size_t>(a[1], std::size(fds));
            iovec local{fds, count * sizeof(pollfd)};
            iovec remote{reinterpret_cast<void *>(a[0]), count * sizeof(pollfd)};
            if (count == 0 || ::process_vm_readv(::getpid(), &local, 1, &remote, 1, 0) != ssize_t(local.iov_len))
                return Call::Wakeup;
            Call kind = Call::Wakeup;
            for (std::size_t i = 0; i < count; ++i) {
                const Call k = fdKind(fds[i].fd);
                if (k == Call::Socket)
                    return Call::Socket;
                if (k == Call::File)
                    kind = Call::File;
            }
            return kind;
        }
        default:
            return Call::Other;
        }
    }

    /// The code of the libraries loaded now (and the test program), by
    /// address: who the window's thread was waiting for is the first
    /// library on its stack, above its call, that isn't the C or C++
    /// library's own (a lock's or a condition's code): libxcb waiting for
    /// the X server's answer, libmpv for mpv, the graphics driver, Qt.
    struct CodeRange
    {
        quintptr lo = 0;
        quintptr hi = 0;
        int module = -1;
    };
    void findCode()
    {
        m_code.clear();
        m_modules.clear();
        dl_iterate_phdr([](dl_phdr_info *info, size_t, void *data) {
            auto *self = static_cast<StallMeter *>(data);
            QByteArray name = info->dlpi_name && *info->dlpi_name ? QByteArray(info->dlpi_name)
                                                                  : QCoreApplication::applicationFilePath().toLocal8Bit();
            name = name.mid(name.lastIndexOf('/') + 1);
            if (!info->dlpi_name || !*info->dlpi_name)
                name += " (the app's code and the test's)";
            const bool passOver = name.startsWith("libc.so") || name.startsWith("ld-linux")
                                  || name.startsWith("libstdc++") || name.startsWith("libgcc_s")
                                  || name.startsWith("libpthread") || name.startsWith("linux-vdso");
            const int module = passOver ? -1 : int(self->m_modules.size());
            if (!passOver)
                self->m_modules.push_back(name);
            for (int i = 0; i < info->dlpi_phnum; ++i) {
                const ElfW(Phdr) &ph = info->dlpi_phdr[i];
                if (ph.p_type == PT_LOAD && (ph.p_flags & PF_X))
                    self->m_code.push_back({quintptr(info->dlpi_addr + ph.p_vaddr),
                                            quintptr(info->dlpi_addr + ph.p_vaddr + ph.p_memsz), module});
            }
            return 0;
        }, this);
        std::sort(m_code.begin(), m_code.end(), [](const CodeRange &a, const CodeRange &b) { return a.lo < b.lo; });
        m_moduleNs.reset(new std::atomic<qint64>[m_modules.size() + 1]);
        for (std::size_t i = 0; i <= m_modules.size(); ++i)
            m_moduleNs[i] = 0;
    }
    /// The library whose code a word of the stack points into: its index,
    /// -1 for one passed over (the C library's), -2 for none.
    int codeAt(quintptr address) const
    {
        auto it = std::upper_bound(m_code.begin(), m_code.end(), address,
                                   [](quintptr a, const CodeRange &r) { return a < r.lo; });
        if (it == m_code.begin())
            return -2;
        --it;
        return address < it->hi ? it->module : -2;
    }
    /// The first library, above `sp`, that the blocked thread's stack
    /// returns into, past the C library's own: a scan of the stack's words
    /// for addresses of code (no frame pointers needed), read from this
    /// process's own memory, which stays put while the thread is blocked.
    /// m_modules.size() where none is found.
    int whoWaits(quintptr sp) const
    {
        const int none = int(m_modules.size());
        if (sp == 0)
            return none;
        quintptr words[512];
        iovec local{words, sizeof words};
        iovec remote{reinterpret_cast<void *>(sp), sizeof words};
        const ssize_t got = ::process_vm_readv(::getpid(), &local, 1, &remote, 1, 0);
        for (ssize_t i = 0; i < got / ssize_t(sizeof(quintptr)); ++i) {
            const int module = codeAt(words[i]);
            if (module >= 0 && followsACall(words[i]))
                return module;
        }
        return none;
    }
    /// Whether the code just before `address` is a call, as before a return
    /// address (x86-64: a direct call, or an indirect one through a
    /// register or memory, ModRM's reg field 2). A word of the stack that
    /// only happens to point into some library's code, a function's
    /// address kept in a variable or left over, mostly isn't one.
    static bool followsACall(quintptr address)
    {
#if defined(__x86_64__)
        unsigned char code[7];
        iovec local{code, sizeof code};
        iovec remote{reinterpret_cast<void *>(address - sizeof code), sizeof code};
        if (::process_vm_readv(::getpid(), &local, 1, &remote, 1, 0) != ssize_t(sizeof code))
            return false;
        const auto at = [&](int back) { return code[sizeof code - back]; };
        if (at(5) == 0xE8)
            return true;   // call rel32
        for (int back : {2, 3, 6, 7}) {
            if (at(back) == 0xFF && ((at(back - 1) >> 3) & 7) == 2)
                return true;   // call r/m64
        }
        return false;
#else
        Q_UNUSED(address);
        return true;
#endif
    }
#endif

    /// A thread of the test's own reads the window's thread's state every
    /// millisecond. A wait is a stretch of readings that saw it blocked
    /// without its having run in between; one that starts between two
    /// readings counts from the second, so a reading late (this thread
    /// waiting for a CPU) can shorten a wait, never lengthen one.
    void startWatching()
    {
        stopWatching();
        m_longestWaitNs = 0;
        m_onDiskNs = 0;
        for (std::atomic<qint64> &ns : m_inCallNs)
            ns = 0;
        m_otherCall = -1;
        m_watched = false;
        m_callsWatched = false;
#ifdef Q_OS_LINUX
        const long tid = ::syscall(SYS_gettid);
        const QByteArray dir = "/proc/self/task/" + QByteArray::number(qlonglong(tid));
        const int statFd = ::open((dir + "/stat").constData(), O_RDONLY | O_CLOEXEC);
        const int schedFd = ::open((dir + "/schedstat").constData(), O_RDONLY | O_CLOEXEC);
        const int syscallFd = ::open((dir + "/syscall").constData(), O_RDONLY | O_CLOEXEC);
        Seen first;
        if (statFd < 0 || schedFd < 0 || !readSeen(statFd, schedFd, first)) {
            if (statFd >= 0)
                ::close(statFd);
            if (schedFd >= 0)
                ::close(schedFd);
            if (syscallFd >= 0)
                ::close(syscallFd);
            return;
        }
        m_watched = true;
        m_watching = true;
        m_callsWatched = syscallFd >= 0;
        findCode();
        m_watcher = std::thread([this, statFd, schedFd, syscallFd] {
            QElapsedTimer clock;
            clock.start();
            Seen last;
            qint64 lastT = 0;
            qint64 since = 0;   // the wait seen now started by then
            bool waiting = false;
            while (m_watching.load(std::memory_order_relaxed)) {
                Seen now;
                if (!readSeen(statFd, schedFd, now))
                    break;
                const qint64 t = clock.nsecsElapsed();
                // Time between two readings counts as a wait only if both
                // saw the thread blocked and it didn't run in between: the
                // same wait all along. A reading late (this thread waiting
                // for a CPU) then shortens a wait, never lends a wait the
                // time the window worked or sat in another call.
                const bool sameWait = now.blocked && last.blocked && now.onCpuNs == last.onCpuNs;
                if (sameWait && now.onDisk && last.onDisk)
                    m_onDiskNs += t - lastT;
                if (sameWait && syscallFd >= 0) {
                    long long number = -1;
                    quintptr sp = 0;
                    const Call kind = callKind(syscallFd, number, sp);
                    m_inCallNs[std::size_t(kind)] += t - lastT;
                    m_moduleNs[whoWaits(sp)] += t - lastT;
                    if (kind == Call::Other && number >= 0)
                        m_otherCall = number;
                }
                lastT = t;
                if (now.blocked && waiting && now.onCpuNs == last.onCpuNs) {
                    m_longestWaitNs = std::max(m_longestWaitNs.load(), t - since);
                } else {
                    waiting = now.blocked;
                    since = t;
                }
                last = now;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            ::close(statFd);
            ::close(schedFd);
            if (syscallFd >= 0)
                ::close(syscallFd);
        });
#endif
    }
    void stopWatching()
    {
        m_watching = false;
        if (m_watcher.joinable())
            m_watcher.join();
    }

    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_last = 0;
    qint64 m_lastWaitNs = -1;
    qint64 m_lastCpuNs = -1;
    qint64 m_longest = 0;
    qint64 m_longestOwnWork = -1;
    qint64 m_longestWall = 0;
    qint64 m_longestComposing = 0;
    // The software OpenGL's composing (leaveOutComposing()), in ns: all of
    // it but its waits for a CPU, and its time on a CPU.
    bool m_composing = false;
    qint64 m_composeStartNs = 0;
    qint64 m_composeStartWaitNs = -1;
    qint64 m_composeStartCpuNs = -1;
    qint64 m_composedNs = 0;
    qint64 m_composedCpuNs = 0;
    qint64 m_lastComposedNs = 0;
    qint64 m_lastComposedCpuNs = 0;
    QPointer<QOpenGLWidget> m_video;   // whose composing is left out
    QString m_composingShared;
    std::thread m_watcher;
    std::atomic<bool> m_watching{false};
    std::atomic<qint64> m_longestWaitNs{0};
    bool m_watched = false;

    /// What the window's thread was blocked on, so far (blockedSoFar()):
    /// waiting for the disk (state D, seen by the watching thread), pages
    /// it had to read from the disk (major faults: code or data not in
    /// memory yet), and the X server's waits for a CPU (VP_XVFB_PID, which
    /// tests/tools/with-xvfb.sh sets): the window waits for its answers. In
    /// ms and counts, -1 where not known.
    struct Blocked
    {
        qint64 onDiskMs = -1;
        qint64 majorFaults = -1;
        qint64 xServerCpuWaitMs = -1;
        qint64 xServerCpuMs = -1;   // the X server's own work: its time on a CPU
        std::array<qint64, kCalls> inCallMs = filled(-1);   // by Call
        long long otherCall = -1;   // the last call of kind Other seen, its number
        QList<qint64> fromMs;   // by library, as StallMeter::m_modules, and one more for "not found"
        const std::vector<QByteArray> *modules = nullptr;
        static std::array<qint64, kCalls> filled(qint64 v)
        {
            std::array<qint64, kCalls> a;
            a.fill(v);
            return a;
        }
        Blocked since(const Blocked &before) const
        {
            const auto less = [](qint64 a, qint64 b) { return a >= 0 && b >= 0 ? a - b : -1; };
            Blocked d{less(onDiskMs, before.onDiskMs), less(majorFaults, before.majorFaults),
                      less(xServerCpuWaitMs, before.xServerCpuWaitMs), less(xServerCpuMs, before.xServerCpuMs)};
            for (int i = 0; i < kCalls; ++i)
                d.inCallMs[i] = less(inCallMs[i], before.inCallMs[i]);
            d.otherCall = otherCall;
            d.modules = modules;
            if (fromMs.size() == before.fromMs.size()) {
                for (qsizetype i = 0; i < fromMs.size(); ++i)
                    d.fromMs << fromMs[i] - before.fromMs[i];
            }
            return d;
        }
        QString said() const
        {
            QStringList parts;
            if (onDiskMs >= 0)
                parts << QStringLiteral("%1 ms of it waiting for the disk").arg(onDiskMs);
            if (majorFaults >= 0)
                parts << QStringLiteral("%1 pages read from the disk").arg(majorFaults);
            if (xServerCpuWaitMs >= 0 && xServerCpuMs >= 0)
                parts << QStringLiteral("the X server ran %1 ms and waited %2 ms for a CPU meanwhile")
                             .arg(xServerCpuMs).arg(xServerCpuWaitMs);
            else if (xServerCpuWaitMs >= 0)
                parts << QStringLiteral("the X server waited %1 ms for a CPU meanwhile").arg(xServerCpuWaitMs);
            QString said = parts.join(QStringLiteral(", "));
            // The calls it waited in, the longest first; none under 1 ms.
            std::array<int, kCalls> order;
            for (int i = 0; i < kCalls; ++i)
                order[i] = i;
            std::stable_sort(order.begin(), order.end(), [this](int a, int b) { return inCallMs[a] > inCallMs[b]; });
            QStringList calls;
            for (int i : order) {
                if (inCallMs[i] < 1)
                    continue;
                calls << QStringLiteral("%1 ms %2").arg(inCallMs[i]).arg(callSaid(Call(i), otherCall));
            }
            if (inCallMs[0] >= 0)
                said += QStringLiteral("; waited in: %1")
                            .arg(calls.isEmpty() ? QStringLiteral("nothing") : calls.join(QStringLiteral(", ")));
            // Whose code waited, the three longest; none under 1 ms.
            if (modules && fromMs.size() == qsizetype(modules->size()) + 1) {
                QList<qsizetype> byTime;
                for (qsizetype i = 0; i < fromMs.size(); ++i) {
                    if (fromMs[i] >= 1)
                        byTime << i;
                }
                std::stable_sort(byTime.begin(), byTime.end(), [this](qsizetype a, qsizetype b) { return fromMs[a] > fromMs[b]; });
                QStringList from;
                for (qsizetype i : byTime.mid(0, 3)) {
                    from << QStringLiteral("%1 ms %2").arg(fromMs[i]).arg(
                        i < qsizetype(modules->size()) ? QString::fromLocal8Bit((*modules)[i])
                                                        : QStringLiteral("(no library found)"));
                }
                if (!from.isEmpty())
                    said += QStringLiteral("; for: ") + from.join(QStringLiteral(", "));
            }
            return said;
        }
    };
    static QString callSaid(Call call, long long otherCall)
    {
        switch (call) {
        case Call::Lock:
            return QStringLiteral("on a lock or another thread (futex)");
        case Call::Socket:
            return QStringLiteral("on a socket, the X server's answers (poll, read)");
        case Call::Wakeup:
            return QStringLiteral("on a pipe or event of the app's (poll, read)");
        case Call::Sync:
            return QStringLiteral("syncing files to disk (fsync)");
        case Call::File:
            return QStringLiteral("on files (open, stat, read)");
        case Call::Sleep:
            return QStringLiteral("asleep (nanosleep)");
        case Call::Fault:
            return QStringLiteral("outside a call (a page read in)");
        case Call::Other:
            break;
        }
        return otherCall >= 0 ? QStringLiteral("in other calls (the last, number %1)").arg(otherCall)
                              : QStringLiteral("in other calls");
    }
    Blocked blockedSoFar() const
    {
        Blocked b;
#ifdef Q_OS_LINUX
        if (m_watched)
            b.onDiskMs = m_onDiskNs.load() / 1000000;
        if (m_watched && m_callsWatched) {
            for (int i = 0; i < kCalls; ++i)
                b.inCallMs[i] = m_inCallNs[i].load() / 1000000;
            b.otherCall = m_otherCall.load();
            b.modules = &m_modules;
            for (std::size_t i = 0; i <= m_modules.size(); ++i)
                b.fromMs << m_moduleNs[i].load() / 1000000;
        }
        if (std::FILE *f = std::fopen("/proc/thread-self/stat", "r")) {
            char buf[1024];
            const size_t n = std::fread(buf, 1, sizeof buf - 1, f);
            std::fclose(f);
            buf[n] = '\0';
            // After the name: state ppid pgrp session tty tpgid flags minflt
            // cminflt majflt.
            if (const char *close = std::strrchr(buf, ')')) {
                long long majflt = -1;
                if (std::sscanf(close + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %lld", &majflt) == 1)
                    b.majorFaults = majflt;
            }
        }
        static const QByteArray xServer = qgetenv("VP_XVFB_PID");
        if (!xServer.isEmpty()) {
            if (std::FILE *f = std::fopen(("/proc/" + xServer + "/schedstat").constData(), "r")) {
                long long onCpu = 0;
                long long waiting = -1;
                if (std::fscanf(f, "%lld %lld", &onCpu, &waiting) == 2 && waiting >= 0) {
                    b.xServerCpuWaitMs = waiting / 1000000;
                    b.xServerCpuMs = onCpu / 1000000;
                }
                std::fclose(f);
            }
        }
#endif
        return b;
    }
    std::atomic<qint64> m_onDiskNs{0};
    std::array<std::atomic<qint64>, kCalls> m_inCallNs{};   // by Call, while blocked
    std::atomic<long long> m_otherCall{-1};
    bool m_callsWatched = false;
#ifdef Q_OS_LINUX
    std::vector<CodeRange> m_code;   // set before the watching thread starts
#endif
    std::vector<QByteArray> m_modules;
    std::unique_ptr<std::atomic<qint64>[]> m_moduleNs;   // by m_modules, and one more for "not found"
    Blocked m_lastBlocked;
    Blocked m_longestBlocked;
};

/// A drive that hangs where a test says: the reading stops before each
/// folder it holds, until the test lets it go. No sleeping and no timing,
/// so each test knows exactly how far the reading has got.
class DriveGate
{
public:
    DriveGate()
    {
        media::setFolderHookForTests([this](const QString &folder) { arrive(folder); });
    }
    ~DriveGate()
    {
        releaseAll();
        // Readings let go, stopped or not, end before the hook (which
        // points here) goes: a reading still using it would crash later.
        if (!FolderScan::waitForAllThreads(30000))
            qFatal("a folder reading did not end");
        media::setFolderHookForTests({});
    }
    void hold(const QString &folder)
    {
        const std::lock_guard<std::mutex> lock(m_lock);
        m_held.insert(folder);
    }
    void releaseAll()
    {
        const std::lock_guard<std::mutex> lock(m_lock);
        m_open = true;
        m_changed.notify_all();
    }
    /// Lets every reading go on by itself once `ms` have passed, unless the
    /// test released it before: a reading the code under test waits for
    /// without end can't hang the test.
    void releaseAllAfter(int ms)
    {
        const std::lock_guard<std::mutex> lock(m_lock);
        m_openAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        m_changed.notify_all();
    }
    /// Lets the reading go on past `folder` alone.
    void release(const QString &folder)
    {
        const std::lock_guard<std::mutex> lock(m_lock);
        m_held.remove(folder);
        m_changed.notify_all();
    }
    /// Waits (without running the window's event loop) until a reading
    /// stops at `folder`. True if it did within `ms`.
    bool waitUntilHeldAt(const QString &folder, int ms = 10000)
    {
        std::unique_lock<std::mutex> lock(m_lock);
        return m_changed.wait_for(lock, std::chrono::milliseconds(ms), [&] { return m_waiting.contains(folder); });
    }

private:
    void arrive(const QString &folder)
    {
        std::unique_lock<std::mutex> lock(m_lock);
        const auto letGo = [&] {
            return m_open || !m_held.contains(folder)
                || (m_openAt && std::chrono::steady_clock::now() >= *m_openAt);
        };
        if (letGo())
            return;
        m_waiting.insert(folder);
        m_changed.notify_all();
        while (!letGo()) {
            if (m_openAt)
                m_changed.wait_until(lock, *m_openAt);
            else
                m_changed.wait(lock);
        }
        m_waiting.remove(folder);
    }

    std::mutex m_lock;
    std::condition_variable m_changed;
    QSet<QString> m_held;
    QSet<QString> m_waiting;
    bool m_open = false;
    std::optional<std::chrono::steady_clock::time_point> m_openAt;   // releaseAllAfter()
};

/// Where the big trees of the library tests go: memory (/dev/shm) where
/// Linux has it, as tens of thousands of files are made there in a moment
/// rather than seconds; the system's temporary folder elsewhere. Read back
/// right after they are made, they come from memory either way.
QString fastTempTemplate()
{
#ifdef Q_OS_LINUX
    const QFileInfo shm(QStringLiteral("/dev/shm"));
    if (shm.isDir() && shm.isWritable())
        return QStringLiteral("/dev/shm/tst_big_folder-XXXXXX");
#endif
    return QDir::tempPath() + QStringLiteral("/tst_big_folder-XXXXXX");
}

/// Makes the media file `path` (and its folder): a copy of a real clip, or
/// an empty file.
bool makeFile(const QString &path, const QString &copyOf = QString())
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    return copyOf.isEmpty() ? bigfolder::touchFile(path) : QFile::copy(copyOf, path);
}

// The owner's bar for opening or dropping a big folder.
constexpr qint64 kFirstFileMs = 2000;   // the first file plays within this (see check())
constexpr qint64 kStallMs = 250;        // the window never stops answering longer

// A network drive that is slow to answer (SlowDrive.h): each look at a path
// on it takes this long, and a film's first look is several of them (a
// share at a 100 ms round trip took 0.8-1.8 s for it). Meanwhile the
// window never waits longer than kNetworkStallMs at a stretch
// (StallMeter::longestWait()). It waits 0.1 s at most for the drive, by
// design; a window that waited for even one look would wait longer than
// that bar. Nor does it stop answering for longer than kNetworkBusyMs all
// told (StallMeter::longest()): its 0.1 s wait, its own work (drawing
// too), and its short waits for mpv and the X server. That is the owner's
// bar for big folders (kStallMs, 0.25 s). The most seen was 0.18 s, beside
// the whole test suite on two cores, also with two CPU hogs there, in 80
// runs (it was 0.22-0.33 s there while the software OpenGL drew on threads
// of its own, which the window waited for: see initTestCase()). A window
// that waited for a drive that hangs (kHeldLookMs), kept asking a slow one
// in a loop for a film's first look, or did 0.15 s of its own work after
// its 0.1 s wait, stops longer than that.
constexpr int kSlowLookMs = 300;
constexpr qint64 kNetworkStallMs = 200;
constexpr qint64 kNetworkBusyMs = kStallMs;
static_assert(kSlowLookMs > kNetworkStallMs, "a look the window waits for must fail the bar");
// A drive that hangs until the test lets it go; at most this long, so a
// window that waits for it fails the test rather than hang it.
constexpr int kHeldLookMs = 2000;
// Each look 0.12 s, over the window's 0.1 s wait: a look at one file
// answers well before a look at six.
constexpr int kOutOfOrderLookMs = 120;
// Each look 50 ms, for the tests that count where the looks are made, not
// how long the window waits: slow enough to be a network drive, quick
// enough to cost little.
constexpr int kNotMediaLookMs = 50;

/// In a test function: the slow drive works where the tests run on CI
/// (Linux), and there a test that needs it fails without it, rather than
/// pass without a slow drive. Elsewhere it is skipped.
#ifdef Q_OS_LINUX
#define REQUIRE_SLOW_DRIVE() \
    QVERIFY2(slowdrive::available(), "the stand-in for a slow network drive doesn't work in this build")
#else
#define REQUIRE_SLOW_DRIVE() \
    do { \
        if (!slowdrive::available()) \
            QSKIP("the stand-in for a slow network drive is for Linux"); \
    } while (false)
#endif


struct Times
{
    qint64 call = -1;        // the open or drop call itself
    qint64 firstRow = -1;    // the first file is in the list
    qint64 allRows = -1;     // all of them
    qint64 playing = -1;     // the first file plays
    qint64 readerCpuWait = -1;  // the reading thread's waits for a CPU until it handed the first file over
    qint64 appCpuMeanwhile = -1;  // the app's other threads' CPU time from the call until then
    qint64 readerWaitLeftOut = 0;  // of those waits, the ones left out of the first file's time (firstFileOwn())
    qint64 longestStall = -1;      // waits for a CPU left out (see StallMeter)
    qint64 longestStallWork = -1;  // the window's own work in it
    qint64 longestStallWall = -1;  // as the wall clock saw it
    qint64 longestStallComposing = -1;  // software OpenGL's composing left out of it
    QString longestStallBlocked;   // what the window was blocked on in it (StallMeter::longestBlockedSaid())
    QString composingShared;   // StallMeter::composingShared()
};

} // namespace

class TestBigFolder : public QObject
{
    Q_OBJECT
private slots:
    void cleanupTestCase()
    {
        ownsettings::remove();
    }

    void initTestCase()
    {
#ifdef Q_OS_MACOS
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
#endif
        // Settings of this process alone, in a test folder (OwnSettings.h).
        ownsettings::use(QStringLiteral("tst_big_folder"));

        // The software OpenGL of the tests (Mesa's llvmpipe) draws on the
        // thread that asks it to, not on threads of its own: so drawing is
        // the window's own work, which StallMeter counts in full, its waits
        // for a CPU left out. With threads of its own, the window waits for
        // them while they draw (a frame flushed, a buffer swapped): beside
        // the whole test suite on two cores they wait for a CPU too, and
        // the window was blocked 0.09-0.1 s more for them in one stall, on
        // top of its 0.1 s wait for a slow drive and its own work (0.22-0.33
        // s in all). A real graphics card draws such a frame in a moment.
        // Set before the first window here makes the driver start.
        if (!qEnvironmentVariableIsSet("LP_NUM_THREADS"))
            qputenv("LP_NUM_THREADS", "0");

        QVERIFY(m_dir.isValid());
        QElapsedTimer made;
        made.start();
        m_tree = bigfolder::make(m_dir.path(), kData + QStringLiteral("/clip_160x90.mp4"));
        QVERIFY(m_tree.ok);
        report(QStringLiteral("made the folder: %1 media files, %2 other entries, %3 ms")
                   .arg(m_tree.expected.size()).arg(m_tree.otherEntries).arg(made.elapsed()));

        // The first picture a process draws has the graphics driver build
        // the player's shaders, on the window's thread: with software
        // OpenGL, 70-90 ms more on an idle machine and well over 100 ms
        // more on a busy one, like GitHub's, where the first case here
        // twice stopped the window for 266-276 ms. The driver keeps them
        // on disk for every later window. That is not the reading of a
        // folder, which these cases hold to the owner's bar (kStallMs), so
        // a clip of the folder's kind is drawn first, in a window of its
        // own: its picture, and the controls laid over a picture drawn in
        // the video's own window (MpvVideoWidget::isDirect()), which takes
        // OpenGL programs of its own.
        //
        // Meanwhile the window's thread syncs nothing to disk. Qt would keep
        // each OpenGL program it builds (the window's picture, the controls
        // over the video) in a cache on disk, saved and synced from the
        // thread that built it: the window's, the first time a program is
        // built on a computer (and again after a new graphics driver). A
        // sync waits until the disk has written everything else pending on
        // it: 0.1 s and more on a disk busy with other programs, as GitHub's
        // runners are while the tests start (OwnSettings.h). The first case
        // here, the first to lay the controls over the video, stopped the
        // window for 278 ms once there, its own work 43 ms of it. So the app
        // keeps no such cache (MpvVideoWidget). Qt's cache folder is emptied
        // first, as on a computer the player has never run on. The app's
        // settings are left out: on Linux alone they are a file Qt syncs,
        // here in memory (OwnSettings.h); a person's player saves them to
        // the registry or the Mac's preferences.
#ifdef Q_OS_LINUX
        QVERIFY2(disksyncs::available(), "the syncs to disk can't be watched in this build");
#endif
        QDir(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/qtshadercache-")
             + QSysInfo::buildAbi())
            .removeRecursively();
        const QString settingsFolder = QFileInfo(QSettings().fileName()).absolutePath();
        QElapsedTimer warm;
        warm.start();
        disksyncs::start();
        {
            MainWindow window;
            window.player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
            window.player()->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            auto *video = window.findChild<MpvVideoWidget *>();
            QVERIFY(video);
            QTRY_VERIFY_WITH_TIMEOUT(video->isReady() || video->hasFailed(), 10000);
            window.openFiles({kData + QStringLiteral("/clip_160x90.mp4")});
            MpvPlayer *player = window.player();
            QTRY_VERIFY_WITH_TIMEOUT(player->isVideoSizeSettled() && player->position() > 0.2, 10000);
            // The controls over the video, drawn in its own window. On a
            // Mac that window takes the mouse itself (forwardsInput()), so
            // they are never laid over it: with them the picture is drawn
            // in the player's window.
#ifdef Q_OS_MACOS
            QVERIFY(video->forwardsInput());
            QTRY_VERIFY_WITH_TIMEOUT(window.controlsShown() && !video->isDirect(), 10000);
#else
            QTRY_VERIFY_WITH_TIMEOUT(video->hasOverlay(), 10000);
#endif
            QSignalSpy drawn(video, &MpvVideoWidget::frameSwapped);
#ifdef Q_OS_MACOS
            QTRY_VERIFY_WITH_TIMEOUT(drawn.count() >= 2 && window.controlsShown() && !video->isDirect(), 10000);
#else
            QTRY_VERIFY_WITH_TIMEOUT(drawn.count() >= 2 && video->hasOverlay(), 10000);
#endif
        }
        QStringList synced;
        double syncedMs = 0;
        for (const disksyncs::Sync &sync : disksyncs::stop()) {
            if (sync.file.startsWith(settingsFolder + QLatin1Char('/')))
                continue;
            QString file = sync.file;   // a file saved whole is synced under a name of its own
            file.remove(QStringLiteral(" (deleted)"));
            synced.append(QStringLiteral("%1 (%2 ms)").arg(file).arg(sync.ms, 0, 'f', 1));
            syncedMs += sync.ms;
        }
        QVERIFY2(synced.isEmpty(),
                 qPrintable(QStringLiteral("the window's thread synced %1 files to disk while it drew its first "
                                           "pictures, %2 ms in all: %3")
                                .arg(synced.size()).arg(syncedMs, 0, 'f', 1).arg(synced.join(QStringLiteral(", ")))));
        ownsettings::remove();
        ownsettings::use(QStringLiteral("tst_big_folder"));
        report(QStringLiteral("drew a first picture: %1 ms").arg(warm.elapsed()));
    }

    void init()
    {
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // A file that plays runs on until the test is over: the tests'
        // clips last 1-2 s, and a check made once a folder is read ("the
        // first file still plays") must not depend on the reading beating
        // the clip's end, which it may not on a busy machine. A file that
        // can't play still fails at once.
        m_window->player()->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        // Shorter on Linux CI, at the same width: half the pixels to draw
        // in software (ShortWindow.h).
        shortwindow::apply(m_window.get());
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        QTRY_VERIFY_WITH_TIMEOUT(video->isReady() || video->hasFailed(), 10000);
    }

    void cleanup() { m_window.reset(); }

    void openBigFolder()
    {
        const Times t = measure([this] { m_window->openFiles({m_tree.root}); });
        check(t, QStringLiteral("open"));
    }

    void dropBigFolder()
    {
        const Times t = measure([this] {
            QMimeData mime;
            mime.setUrls({QUrl::fromLocalFile(m_tree.root)});
            const QPoint pos(m_window->width() / 2, m_window->height() / 2);
            QDragEnterEvent enter(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(m_window.get(), &enter);
            QDropEvent drop(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(m_window.get(), &drop);
        });
        check(t, QStringLiteral("drop"));
    }

    void openAWholeMusicLibrary()
    {
        // A music library laid out artist / album: 400 artists with 15
        // albums each, 6,400 folders and 6,000 songs. The whole of it is
        // listed, held to the same bar. (It once stopped after 5,000
        // folders, at 4,687 songs, and said nothing.)
        QTemporaryDir tmp(fastTempTemplate());
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + QStringLiteral("/Music");
        QStringList expected;
        QElapsedTimer made;
        made.start();
        QDir dir;
        QVERIFY(dir.mkpath(root));
        for (int artist = 1; artist <= 400; ++artist) {
            const QString artistDir = root + QStringLiteral("/Artist %1").arg(artist);
            QVERIFY(dir.mkdir(artistDir));
            for (int album = 1; album <= 15; ++album) {
                const QString albumDir = artistDir + QStringLiteral("/Album %1").arg(album);
                QVERIFY(dir.mkdir(albumDir));
                const QString song = albumDir + QStringLiteral("/01 Song.ogg");
                QVERIFY(expected.isEmpty() ? QFile::copy(kData + QStringLiteral("/clip_160x90.mp4"), song)
                                           : bigfolder::touchFile(song));
                expected.append(song);
            }
        }
        report(QStringLiteral("made the library: %1 ms").arg(made.elapsed()));
        const Times t = measure([&] { m_window->openFiles({root}); }, expected);
        check(t, QStringLiteral("open, music library"), expected);
        QVERIFY(!shownMessage().contains(QLatin1String("left out")));
    }

    void openAFolderOf25000Files()
    {
        // 25,000 songs in one folder: all are listed, held to the same bar.
        // (It once stopped at 20,000.)
        QTemporaryDir tmp(fastTempTemplate());
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + QStringLiteral("/All");
        QStringList expected;
        QElapsedTimer made;
        made.start();
        QVERIFY(QDir().mkpath(root));
        for (int i = 1; i <= 25000; ++i) {
            const QString song = root + QStringLiteral("/Track %1.mp3").arg(i);
            QVERIFY(i == 1 ? QFile::copy(kData + QStringLiteral("/clip_160x90.mp4"), song) : bigfolder::touchFile(song));
            expected.append(song);
        }
        report(QStringLiteral("made the folder: %1 ms").arg(made.elapsed()));
        const Times t = measure([&] { m_window->openFiles({root}); }, expected);
        check(t, QStringLiteral("open, 25,000 files"), expected);
        QVERIFY(!shownMessage().contains(QLatin1String("left out")));
    }

    void theAppsOwnThreadsStarvingTheReaderCount()
    {
        // The first file's time leaves out the reading thread's waits for a
        // CPU that other programs cause, not those the app's own threads
        // cause (check()): a player that keeps the CPUs busy with work of
        // its own while a folder is read (say, the songs' lengths, read on
        // threads of its own at once) keeps the person waiting. Here 16
        // threads of the app spin on the reading thread's one CPU until it
        // hands the first file over, after 0.2 s more work of its own: it
        // waits 3 s or more for that CPU, and the player fails the owner's
        // bar, as it would with all of the waits counted. Left out, they
        // would leave it about 0.3 s of its 3.5 s.
#ifndef Q_OS_LINUX
        QSKIP("a thread's waits for a CPU are told apart on Linux only");
#else
        QVERIFY(StallMeter::threadWaitsForACpuNs() >= 0 && StallMeter::processCpuNs() >= 0);
        // The window's thread on one of its CPUs until the hand-over: the
        // reading thread and the spinning ones, both started from it,
        // inherit that (threads started later, like the first file's look,
        // don't).
        const pid_t windowTid = pid_t(::syscall(SYS_gettid));
        cpu_set_t all;
        CPU_ZERO(&all);
        QCOMPARE(sched_getaffinity(0, sizeof all, &all), 0);
        int one = 0;
        while (one < CPU_SETSIZE && !CPU_ISSET(one, &all))
            ++one;
        QVERIFY(one < CPU_SETSIZE);
        cpu_set_t only;
        CPU_ZERO(&only);
        CPU_SET(one, &only);
        QCOMPARE(sched_setaffinity(0, sizeof only, &only), 0);
        const auto unpin = qScopeGuard([&all] { sched_setaffinity(0, sizeof all, &all); });

        std::atomic<bool> stop{false};
        std::vector<std::thread> spinners;
        for (int i = 0; i < 16; ++i) {
            spinners.emplace_back([&stop] {
                const QDeadlineTimer limit(30000);   // a reading that never ends fails, not hangs
                while (!stop.load(std::memory_order_relaxed) && !limit.hasExpired()) {
                }
            });
        }
        const auto join = qScopeGuard([&] {
            stop.store(true);
            for (std::thread &s : spinners)
                s.join();
        });
        std::atomic<int> readerCpus{0};
        const Times t = measure([this] { m_window->openFiles({m_tree.root}); }, m_tree.expected, [&] {
            cpu_set_t mine;
            CPU_ZERO(&mine);
            if (sched_getaffinity(0, sizeof mine, &mine) == 0)
                readerCpus.store(CPU_COUNT(&mine));
            timespec start{};
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &start);
            for (timespec now = start; (now.tv_sec - start.tv_sec) * 1000000000LL + now.tv_nsec - start.tv_nsec
                                       < 200000000LL;) {
                clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
            }
            stop.store(true);
            sched_setaffinity(windowTid, sizeof all, &all);
        });
        report(QStringLiteral("the app's own threads starving the reading thread: first file plays %1")
                   .arg(firstFileSaid(t)));
        QVERIFY2(t.playing >= 0, "the first file never played");
        QVERIFY2(readerCpus.load() == 1,
                 qPrintable(QStringLiteral("the reading thread could run on %1 CPUs, not the spinning threads' one")
                                .arg(readerCpus.load())));
        QVERIFY2(t.readerCpuWait >= 1000,
                 qPrintable(QStringLiteral("the reading thread waited only %1 ms for a CPU").arg(t.readerCpuWait)));
        QVERIFY2(firstFileOwn(t) >= kFirstFileMs,
                 qPrintable(QStringLiteral("a player whose own threads kept its reading thread waiting passed the "
                                           "bar: %1").arg(firstFileSaid(t))));
#endif
    }

    void theStallReportNamesWhatTheWindowWaitedIn()
    {
        // A stall's report says which calls the window's thread sat in
        // while it was blocked (StallMeter::Call), so a long one on CI
        // names its wait: a lock (mpv, a helper thread), the X server's
        // answers, a sync to disk. Here the window's thread waits 0.15 s
        // in each kind of call that can be planted without a slow disk,
        // and the report must put that time under the right kind.
#ifndef Q_OS_LINUX
        QSKIP("the calls a thread waits in are told on Linux only");
#else
        static constexpr int kPlantMs = 150;
        // `go` is set once the meter watches, just before the plant: each
        // helper starts its 0.15 s only then, so time the window's thread
        // takes to get going on a busy machine doesn't eat into the wait.
        std::atomic<bool> go{false};
        const auto measureOne = [&go](const std::function<void()> &plant) {
            auto meter = std::make_unique<StallMeter>();
            go = false;
            meter->start();
            meter->tick();
            go = true;
            plant();
            meter->tick();
            meter->stop();
            return meter;
        };
        const auto expect = [](const StallMeter &meter, StallMeter::Call call, const char *what) {
            const QString said = meter.longestBlockedSaid();
            QVERIFY2(meter.longestBlockedIn(call) >= kPlantMs * 2 / 3,
                     qPrintable(QStringLiteral("%1: %2 ms of the stall told under it (%3)")
                                    .arg(QLatin1String(what)).arg(meter.longestBlockedIn(call)).arg(said)));
            for (int i = 0; i < StallMeter::kCalls; ++i) {
                if (StallMeter::Call(i) != call)
                    QVERIFY2(meter.longestBlockedIn(StallMeter::Call(i)) < kPlantMs / 3,
                             qPrintable(QStringLiteral("%1: %2 ms told under another kind of call, %3 (%4)")
                                            .arg(QLatin1String(what)).arg(meter.longestBlockedIn(StallMeter::Call(i)))
                                            .arg(i).arg(said)));
            }
        };

        // A lock another thread holds (futex).
        {
            std::mutex lock;
            std::atomic<bool> held{false};
            go = false;
            std::thread holder([&] {
                std::lock_guard<std::mutex> hold(lock);
                held = true;
                while (!go)
                    std::this_thread::yield();
                std::this_thread::sleep_for(std::chrono::milliseconds(kPlantMs));
            });
            while (!held)
                std::this_thread::yield();
            const auto meter = measureOne([&] { std::lock_guard<std::mutex> wait(lock); });
            holder.join();
            expect(*meter, StallMeter::Call::Lock, "waiting for a lock");
            // Whose wait: the test program's own code (the app's is built
            // into it), past the C library's lock.
            const QByteArray program = QCoreApplication::applicationFilePath().section(QLatin1Char('/'), -1).toLocal8Bit();
            QVERIFY2(meter->longestBlockedFor(program) >= kPlantMs * 2 / 3,
                     qPrintable(QStringLiteral("a lock of the program's own: %1 ms told for %2 (%3)")
                                    .arg(meter->longestBlockedFor(program)).arg(QString::fromLocal8Bit(program))
                                    .arg(meter->longestBlockedSaid())));
        }
        // The X server slow to answer: stopped for a moment (the test's own
        // display, tests/tools/with-xvfb.sh), while the window asks it where
        // the pointer is. The window waits in libxcb for the answer: Qt's
        // thread that reads the X server's socket hands it over, so the
        // window's thread waits on a futex, not on the socket.
        {
            const int xServer = qEnvironmentVariableIntValue("VP_XVFB_PID");
            if (xServer <= 0 || QGuiApplication::platformName() != QLatin1String("xcb")) {
                qInfo("no X server of the test's own (VP_XVFB_PID): its part is left out");
            } else {
                QCursor::pos();   // anything Qt does the first time, before the X server stops
                go = false;
                std::atomic<bool> stopped{false};
                std::thread waker([xServer, &go, &stopped] {
                    while (!go)
                        std::this_thread::yield();
                    ::kill(pid_t(xServer), SIGSTOP);
                    stopped = true;
                    std::this_thread::sleep_for(std::chrono::milliseconds(kPlantMs));
                    ::kill(pid_t(xServer), SIGCONT);
                });
                const auto wake = qScopeGuard([&] {
                    go = true;
                    waker.join();
                    ::kill(pid_t(xServer), SIGCONT);
                });
                const auto meter = measureOne([&stopped] {
                    while (!stopped)
                        std::this_thread::yield();
                    QCursor::pos();
                });
                QVERIFY2(meter->longestBlockedFor("libxcb") >= kPlantMs * 2 / 3,
                         qPrintable(QStringLiteral("the X server stopped: %1 ms told for libxcb (%2)")
                                        .arg(meter->longestBlockedFor("libxcb")).arg(meter->longestBlockedSaid())));
            }
        }
        // An answer on a socket that comes late (as from the X server).
        {
            int pair[2];
            QCOMPARE(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair), 0);
            const auto closeBoth = qScopeGuard([&] { ::close(pair[0]); ::close(pair[1]); });
            const auto meter = measureOne([&] {
                pollfd fds[1] = {{pair[0], POLLIN, 0}};
                ::poll(fds, 1, kPlantMs);
            });
            expect(*meter, StallMeter::Call::Socket, "waiting on a socket");
        }
        // A pipe of the app's own, written late by another thread.
        {
            int pipeFds[2];
            QCOMPARE(::pipe2(pipeFds, O_CLOEXEC), 0);
            const auto closeBoth = qScopeGuard([&] { ::close(pipeFds[0]); ::close(pipeFds[1]); });
            go = false;
            std::thread writer([&] {
                while (!go)
                    std::this_thread::yield();
                std::this_thread::sleep_for(std::chrono::milliseconds(kPlantMs));
                const char c = 'x';
                (void)::write(pipeFds[1], &c, 1);
            });
            const auto meter = measureOne([&] {
                char c;
                (void)::read(pipeFds[0], &c, 1);
            });
            writer.join();
            expect(*meter, StallMeter::Call::Wakeup, "waiting on a pipe");
        }
        // A sleep.
        {
            const auto meter = measureOne([] { std::this_thread::sleep_for(std::chrono::milliseconds(kPlantMs)); });
            expect(*meter, StallMeter::Call::Sleep, "asleep");
        }
#endif
    }

    void aBoundReachedIsSaid()
    {
        // The bounds (200,000 files, 50,000 folders) only stop a runaway
        // walk, such as a whole drive dropped by mistake. When one is
        // reached the window says what was left out. Here the bounds are
        // set low, so a small folder reaches them.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString many = tmp.path() + QStringLiteral("/Many Songs");
        QVERIFY(makeFile(many + QStringLiteral("/song 1.mp4"), kData + QStringLiteral("/clip_160x90.mp4")));
        for (int i = 2; i <= 30; ++i)
            QVERIFY(makeFile(many + QStringLiteral("/song %1.mp4").arg(i)));
        media::setScanLimitsForTests(20, 0);
        const auto undo = qScopeGuard([] { media::setScanLimitsForTests(0, 0); });
        m_window->openFiles({many});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->count(), 20);
        QTRY_COMPARE(shownMessage(), QStringLiteral("Some files were left out: added the first 20 of Many Songs"));
        // And it shows whole in a window of the default size.
        QTRY_COMPARE(m_window->controls()->shownMessage(), shownMessage());

        // Too many folders: the top one and two albums are read.
        const QString lib = tmp.path() + QStringLiteral("/Lib");
        QVERIFY(makeFile(lib + QStringLiteral("/Album 1/song.mp4"), kData + QStringLiteral("/clip_160x90.mp4")));
        for (int i = 2; i <= 5; ++i)
            QVERIFY(makeFile(lib + QStringLiteral("/Album %1/song.mp4").arg(i)));
        media::setScanLimitsForTests(0, 3);
        m_window->openFiles({lib});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders() && m_window->playlist()->count() == 2, 10000);
        QTRY_COMPARE(shownMessage(), QStringLiteral("Some folders were left out: read the first 3 of Lib"));
    }

    void limitReachedExactlyIsNotSaid()
    {
        // The limit reached exactly, then an empty folder: nothing was left
        // out, and nothing is said of it (it once was).
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto undo = qScopeGuard([] { media::setScanLimitsForTests(0, 0); });
        const QString exact = tmp.path() + QStringLiteral("/Exactly");
        QVERIFY(makeFile(exact + QStringLiteral("/song 1.mp4"), kData + QStringLiteral("/clip_160x90.mp4")));
        for (int i = 2; i <= 20; ++i)
            QVERIFY(makeFile(exact + QStringLiteral("/song %1.mp4").arg(i)));
        QVERIFY(QDir().mkpath(exact + QStringLiteral("/Empty")));
        media::setScanLimitsForTests(20, 0);
        m_window->openFiles({exact});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders() && m_window->playlist()->count() == 20, 10000);
        QTest::qWait(200);
        QVERIFY2(!shownMessage().contains(QLatin1String("left out")), qPrintable(shownMessage()));
    }

    void leftOutMessageFitsTheFirstWindow()
    {
        // What was left out comes first and shows whole in a window of the
        // first-run size, for the biggest numbers the bounds give: with a
        // folder name of 8 letters all of it shows (once "The rest were
        // left out", at its end, was cut off); with a long name only the
        // name is shortened, in its middle.
        m_window->resize(WindowSizer::kDefaultSize);
        QTRY_COMPARE(m_window->size(), WindowSizer::kDefaultSize);
        ControlBar *bar = m_window->controls();
        media::LeftOut files;
        files.files = true;
        media::LeftOut folders;
        folders.folders = true;
        media::LeftOut deep;
        deep.deep = true;
        const QString longName = QStringLiteral("My Whole Music Collection From Every Old Drive");
        for (const media::LeftOut &kind : {files, folders, deep}) {
            for (const QString &name : {QStringLiteral("Over200k"), QStringLiteral("ManyFolders"), longName}) {
                const QString text = MainWindow::leftOutMessage(name, kind, media::kMaxFiles);
                QVERIFY(text.startsWith(QLatin1String("Some ")));
                QVERIFY(text.contains(QLatin1String(" left out: ")));
                QVERIFY(text.endsWith(name));
                bar->showMessage(text, 2 * ControlBar::kMessageMs, name);
                QCoreApplication::processEvents();
                const QString shown = bar->shownMessage();
                if (name != longName) {
                    QVERIFY2(shown == text, qPrintable(QStringLiteral("cut off: \"%1\"").arg(shown)));
                } else {
                    // All but the name whole, and a few letters of it.
                    const QString before = text.chopped(name.size());
                    QVERIFY2(shown.startsWith(before) && shown.contains(QChar(0x2026))
                                 && shown.size() >= before.size() + ControlBar::kNameLetters,
                             qPrintable(QStringLiteral("cut off: \"%1\"").arg(shown)));
                }
            }
            // With no name (several things opened at once) too.
            const QString text = MainWindow::leftOutMessage(QString(), kind, media::kMaxFiles);
            bar->showMessage(text, 2 * ControlBar::kMessageMs);
            QCoreApplication::processEvents();
            QVERIFY2(bar->shownMessage() == text, qPrintable(bar->shownMessage()));
        }
    }

    void bigFolderOnASlowDrive()
    {
        // As on a network drive: each folder takes 50 ms to list, 0.8 s for
        // the 16 folders. The window must keep answering all the while, and
        // the list must start filling (and the first file playing) long
        // before the last folder is read.
        media::setFolderDelayForTests(50);
        const auto undo = qScopeGuard([] { media::setFolderDelayForTests(0); });
        const Times t = measure([this] { m_window->openFiles({m_tree.root}); });
        check(t, QStringLiteral("open, slow drive"));
        QVERIFY2(t.allRows >= 16 * 50, "the slow drive was not slow");
        QVERIFY2(t.firstRow < t.allRows / 2, "the list did not fill as the folders were read");
        // Read on the window's own thread, the window would stop for 800 ms
        // or more; read in the background, it stops for a few ms at a time
        // (adding rows, starting the file): under 100 ms even beside full
        // CPU load on 2 cores, once the waits for a CPU are left out (with
        // them, up to ~150 ms there). check() holds it to the owner's bar,
        // kStallMs. (It once saw 439 ms on GitHub: the window waited for mpv
        // to answer a property read as the first file started, 0.2-0.5 s on
        // a busy machine. MpvPlayer now asks without waiting.)
    }

    // These hold the drive at "Extras" (DriveGate) while they act, so the
    // folder is surely still being read: a delay per folder raced, as the
    // window's thread can be held up on a busy runner for longer than the
    // whole reading takes.

    void clearWhileReadingStopsIt()
    {
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        m_window->openFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), m_tree.expected.mid(0, 13), 10000);
        QVERIFY(m_window->isReadingFolders());
        m_window->clearPlaylist();
        QVERIFY(!m_window->isReadingFolders());
        // The drive answers again: what the stopped reading finds is dropped.
        gate.releaseAll();
        QVERIFY(FolderScan::waitForAllThreads(10000));
        QTest::qWait(300);
        QVERIFY(m_window->playlist()->isEmpty());
        QVERIFY(!m_window->isReadingFolders());
    }

    void openingSomethingElseWhileReadingReplacesIt()
    {
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        m_window->openFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), m_tree.expected.mid(0, 13), 10000);
        QVERIFY(m_window->isReadingFolders());
        const QString clip = kData + QStringLiteral("/clip_30s.mp4");
        m_window->openFiles({clip});
        QCOMPARE(m_window->playlist()->files(), QStringList({clip}));
        gate.releaseAll();
        QVERIFY(FolderScan::waitForAllThreads(10000));
        QTest::qWait(300);
        QCOMPARE(m_window->playlist()->files(), QStringList({clip}));
        QVERIFY(!m_window->isReadingFolders());
    }

    void dropOnAPlayingVideoAddsAfterIt()
    {
        // Something plays; a big folder dropped on "Add to playlist" goes
        // after it, in order, without interrupting it.
        const QString clip = kData + QStringLiteral("/clip_30s.mp4");
        m_window->openFiles({clip});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), clip, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        m_window->addFiles({m_tree.root});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({clip}) + m_tree.expected);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QCOMPARE(m_window->player()->currentFile(), clip);
    }

    // As the app starts it (useAppDefaults(): biggest first): a big folder
    // added while something plays is read in the background, its first
    // files at once and the rest in later batches. Its files of a size
    // already listed take their place among them by folder and name, as
    // if all had been opened together: "Zed/Ep 1", listed before, goes
    // after the whole "Show" folder's files of its size. Each batch has
    // to mark its files as joining the sort (Playlist::insert()'s
    // `toSort`): the first one, and those after it.
    void bigFolderTakesItsPlaceByName()
    {
        const QString zed = m_dir.path() + QStringLiteral("/Zed");
        QVERIFY(QDir().mkpath(zed));
        const auto removeZed = qScopeGuard([&] { QDir(zed).removeRecursively(); });
        const QString listed = zed + QStringLiteral("/Ep 1.mp4");
        QVERIFY(bigfolder::touchFile(listed));   // empty, the size of most of the folder's files
        // Alone in its folder: opened as the app starts, a video brings the
        // rest of its folder with it. Bigger than the folder's clip.
        QTemporaryDir own;
        const QString clip = own.filePath(QStringLiteral("Playing.mp4"));
        QVERIFY(QFile::copy(kData + QStringLiteral("/clip_30s.mp4"), clip));
        m_window->useAppDefaults();
        m_window->openFiles({clip});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), clip, 10000);
        m_window->addFiles({listed});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), QStringList({clip, listed}), 10000);
        m_window->addFiles({m_tree.root});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 20000);
        // The folder's real clip is bigger than its empty files, so first
        // of it; the rest keep the folder's order, then the one listed.
        QCOMPARE(m_window->playlist()->files(), QStringList({clip}) + m_tree.expected + QStringList({listed}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QCOMPARE(m_window->player()->currentFile(), clip);
        m_window->player()->stop();   // lets go of the files
    }

    // --- while a folder is still being read (slow drive) -------------------

    void movingRowsWhileReadingKeepsTheFolderTogether()
    {
        // The drive is held at "Extras" (DriveGate), so the folder is still
        // being read, for sure, when the row is moved: its 13 loose files are
        // in the list and the other 1987 come after the move. (A delay per
        // folder raced: on a busy runner the window's thread can be held up
        // longer than the whole reading takes, and then it saw the first
        // files and the end of the reading at once.)
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        // Dropped on the panel between A and B.
        emit m_window->playlistPanel()->pathsDropped({m_tree.root}, 1);
        // A drop is handled on the window's next turn: wait with its
        // events running.
        QTRY_VERIFY_WITH_TIMEOUT(gate.waitUntilHeldAt(extras, 0), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(),
                                  QStringList({a}) + m_tree.expected.mid(0, 13) + QStringList({b}), 10000);
        QVERIFY(m_window->isReadingFolders());
        // A dragged to the end while the folder is still being read.
        m_window->playlist()->move({0}, m_window->playlist()->count());
        QCOMPARE(m_window->playlist()->files(), m_tree.expected.mid(0, 13) + QStringList({b, a}));
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), m_tree.expected + QStringList({b, a}));
        QCOMPARE(m_window->playlist()->current(), a);
    }

    void dropsJoinInTheOrderMade()
    {
        // A folder still being read, then a file right after: it comes
        // after the whole folder, as it was dropped after it.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/tone.opus");
        m_window->openFiles({a});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        DriveGate gate;
        gate.hold(m_tree.root);
        m_window->addFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));
        m_window->addFiles({b});
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a}) + m_tree.expected + QStringList({b}));
        QCOMPARE(m_window->player()->currentFile(), a);
    }

    void replaceThenAddKeepsBoth()
    {
        // Open (replace) a folder, then add a file before its first files
        // are found: the file is not lost, and it shows as soon as the
        // folder's first files do, not only once the whole folder is read.
        // Space or Play pressed before that waits for the folder too, and
        // the first film plays: it brought up "Open Media Files", as if no
        // folder had been opened.
        const QString b = kData + QStringLiteral("/tone.opus");
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(m_tree.root);
        gate.hold(extras);
        m_window->openFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));
        m_window->addFiles({b});
        QVERIFY(m_window->playlist()->isEmpty());   // waits for the list it joins
        QString asked;
        QTimer closeWindow;   // the window that must not come would wait for ever
        connect(&closeWindow, &QTimer::timeout, this, [&asked] {
            if (QWidget *up = QApplication::activeModalWidget()) {
                asked = up->windowTitle();
                up->close();
            }
        });
        closeWindow.start(20);
        m_window->togglePlayPause();
        closeWindow.stop();
        QCOMPARE(asked, QString());
        gate.release(m_tree.root);
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE(m_window->playlist()->files(), m_tree.expected.mid(0, 13) + QStringList({b}));
        QVERIFY(untilLoaded(*m_window->player(), m_tree.expected.first()));
        QVERIFY(!m_window->player()->isPauseAsked());
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), m_tree.expected + QStringList({b}));
    }

    void undoAfterClearWhileReadingBringsBackTheWholeFolder()
    {
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        MpvPlayer *player = m_window->player();
        m_window->openFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), m_tree.expected.mid(0, 13), 10000);
        QVERIFY(untilLoaded(*player, m_tree.expected.first()));
        QVERIFY(m_window->isReadingFolders());
        m_window->clearPlaylist();
        QVERIFY(m_window->playlist()->isEmpty());
        LoadsSince loads(*player);
        m_window->undoClear();
        // The 13 files are back at once, and the folder is read again
        // after them: let the drive answer.
        QCOMPARE(m_window->playlist()->files(), m_tree.expected.mid(0, 13));
        QVERIFY(m_window->isReadingFolders());
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), m_tree.expected);
        QVERIFY(loadedFirst(loads.spy(), m_tree.expected.first()));
        QVERIFY(loads.onlyOnceAfterReading(m_tree.expected.first(), LoadsSince::kQuietMs));
    }

    void playingGoesOnWhenTheListRanOutWhileReading()
    {
        // The top folder holds one file that can't play; the real one is
        // in a subfolder that takes a while to read (held here until the
        // first has failed). When the first fails the list has run out, and
        // the next file found must still play.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + QStringLiteral("/Mix");
        QVERIFY(QDir().mkpath(root + QStringLiteral("/sub")));
        QFile broken(root + QStringLiteral("/a broken.mp4"));
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write("not a video");
        broken.close();
        const QString good = root + QStringLiteral("/sub/clip.mp4");
        QVERIFY(QFile::copy(kData + QStringLiteral("/clip_30s.mp4"), good));
        DriveGate gate;
        gate.hold(root + QStringLiteral("/sub"));
        m_window->openFiles({root});
        QVERIFY(gate.waitUntilHeldAt(root + QStringLiteral("/sub")));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->playlist()->failureOf(broken.fileName()).isEmpty(), 10000);
        QVERIFY(m_window->isReadingFolders());
        QCOMPARE(m_window->playlist()->count(), 1);   // the list has run out
        gate.releaseAll();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), good, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
    }

    void closingWhileReadingDoesNotWait()
    {
        // The drive hangs at "Extras" until the window has closed. A window
        // that waited for the reading without end would wait for that drive
        // for good, so the drive lets go by itself 3 s after the close
        // starts: such a window fails here, on the time it took, instead of
        // hanging until the test runner kills every test left in the run.
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        m_window->openFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), m_tree.expected.mid(0, 13), 10000);
        QVERIFY(m_window->isReadingFolders());
        QElapsedTimer clock;
        gate.releaseAllAfter(3000);
        clock.start();
        m_window.reset();
        const qint64 closeMs = clock.elapsed();
        QVERIFY2(closeMs < 1500, qPrintable(QStringLiteral("close took too long: %1 ms (the bar is 1500 ms; "
                                                           "3000 ms or more means it waited for the held reading)")
                                                .arg(closeMs)));
        gate.releaseAll();
        QVERIFY(FolderScan::waitForAllThreads(2000));
        init();   // a window for cleanup()
    }

    // --- what happens while the drive is held at a folder (DriveGate) ------
    // The big folder's 13 loose files come first; holding the reading at
    // its "Extras" folder leaves exactly those in the list.

    void firstFilesAreSentAtOnce()
    {
        // The first files go to the list as soon as they are read, not on
        // the next batch timer, so the first can start playing at once.
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        m_window->openFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(extras));
        // Only what was posted to the window, no timer.
        QCoreApplication::sendPostedEvents();
        QCOMPARE(m_window->playlist()->files(), m_tree.expected.mid(0, 13));
    }

    void filesFoundAreNotHeldBackByFoldersWithNothingToPlay()
    {
        // A file found just after the first ones went to the list, then
        // folders with only pictures on a drive that takes its time: the
        // file shows within a moment (the next batch, 100 ms on), not when
        // the next file to play is found.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + QStringLiteral("/Photos and clips");
        const QString one = root + QStringLiteral("/a/1.mp4");
        const QString two = root + QStringLiteral("/b/2.mp4");
        QVERIFY(makeFile(one, kData + QStringLiteral("/clip_160x90.mp4")));
        QVERIFY(makeFile(two));
        for (int i = 1; i <= 20; ++i)
            QVERIFY(makeFile(root + QStringLiteral("/p%1/poster.jpg").arg(i, 2, 10, QLatin1Char('0'))));
        DriveGate gate;
        const QString b = root + QStringLiteral("/b");
        const QString hung = root + QStringLiteral("/p03");
        gate.hold(b);
        gate.hold(hung);
        m_window->openFiles({root});
        QVERIFY(gate.waitUntilHeldAt(b));
        QCoreApplication::sendPostedEvents();   // the first batch: 1.mp4 alone
        QCOMPARE(m_window->playlist()->files(), QStringList({one}));
        // 2.mp4 is found a moment after the first batch went, so it waits
        // for the next; then the drive hangs.
        gate.release(b);
        QVERIFY(gate.waitUntilHeldAt(hung));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), QStringList({one, two}), 2000);
        QVERIFY(m_window->isReadingFolders());
    }

    void dotNamesAreSkippedWhereHiddenIsAMarkOfItsOwn()
    {
        // On Windows a ".git" folder or a ".x.mp4" file is not hidden by
        // its name: the name alone must leave it out. Played here by a
        // hidden check that knows only its own mark.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + QStringLiteral("/Library");
        const QString one = root + QStringLiteral("/1.mp4");
        const QString plain = root + QStringLiteral("/Plain/2.mp4");
        QVERIFY(makeFile(one, kData + QStringLiteral("/clip_160x90.mp4")));
        QVERIFY(makeFile(plain));
        QVERIFY(makeFile(root + QStringLiteral("/.git/objects/x.mp4")));
        QVERIFY(makeFile(root + QStringLiteral("/.secret.mp4")));
        QVERIFY(makeFile(root + QStringLiteral("/Marked/3.mp4")));
        QVERIFY(makeFile(root + QStringLiteral("/marked 4.mp4")));
        media::setHiddenCheckForTests([](const QFileInfo &entry) {
            return entry.fileName().startsWith(QLatin1String("Marked"), Qt::CaseInsensitive);
        });
        const auto undo = qScopeGuard([] {
            if (!FolderScan::waitForAllThreads(30000))
                qFatal("a folder reading did not end");
            media::setHiddenCheckForTests({});
        });
        m_window->openFiles({root});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({one, plain}));
    }

    void undoAfterClearAndOpeningAnotherFolderKeepsBoth()
    {
        // Clear while the big folder is read, open another folder, and
        // Undo before that folder's first files come: the big folder comes
        // back whole and plays on, and the other goes after it.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString other = tmp.path() + QStringLiteral("/Other");
        const QStringList otherFiles = {other + QStringLiteral("/a.mp4"), other + QStringLiteral("/b.mp4")};
        QVERIFY(makeFile(otherFiles.at(0), kData + QStringLiteral("/clip_30s.mp4")));
        QVERIFY(makeFile(otherFiles.at(1)));

        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        gate.hold(other);
        m_window->openFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE(m_window->playlist()->count(), 13);
        QVERIFY(untilLoaded(*m_window->player(), m_tree.expected.at(0)));
        m_window->clearPlaylist();
        m_window->openFiles({other});
        QVERIFY(gate.waitUntilHeldAt(other));
        LoadsSince loads(*m_window->player());
        m_window->undoClear();
        QCOMPARE(m_window->playlist()->files(), m_tree.expected.mid(0, 13));
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), m_tree.expected + otherFiles);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QVERIFY(loadedFirst(loads.spy(), m_tree.expected.at(0)));
        QVERIFY(loads.onlyOnceAfterReading(m_tree.expected.at(0)));
        QVERIFY(holdmpv::sameFile(m_window->player()->currentFile(), m_tree.expected.at(0)));
    }

    void undoAfterClearAndOpeningAnotherFolderKeepsTheOrderMade()
    {
        // A plays; the big folder is added, and cleared before any of its
        // files came; another folder is opened, and Undo comes before its
        // files do: A, then the big folder, then the other.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString other = tmp.path() + QStringLiteral("/Other");
        const QStringList otherFiles = {other + QStringLiteral("/a.mp4")};
        QVERIFY(makeFile(otherFiles.at(0)));
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        m_window->openFiles({a});
        QVERIFY(untilLoaded(*m_window->player(), a));

        DriveGate gate;
        gate.hold(m_tree.root);
        gate.hold(other);
        m_window->addFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));
        m_window->clearPlaylist();
        m_window->openFiles({other});
        QVERIFY(gate.waitUntilHeldAt(other));
        LoadsSince loads(*m_window->player());
        m_window->undoClear();
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a}) + m_tree.expected + otherFiles);
        QVERIFY(loadedFirst(loads.spy(), a));
        QVERIFY(loads.onlyOnceAfterReading(a));
        QVERIFY(holdmpv::sameFile(m_window->player()->currentFile(), a));
    }

    void undoBeforeMpvsReportsAreReadKeepsTheFileBroughtBack()
    {
        // A plays; the big folder is added, and the list cleared before any
        // of its files came. Undo comes before the window has read mpv's
        // reports that A loaded and then stopped, and mpv is slow to start A
        // again: a busy computer. Those reports are about A before the
        // Clear, not A asked for again, so A is still on its way: the
        // folder's first files, read again meanwhile, join the list after A
        // rather than taking over as if nothing played.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        MpvPlayer *player = m_window->player();
        m_window->openFiles({a});
        QVERIFY(holdmpv::untilPlaying(*player, a));   // its reports wait unread

        DriveGate gate;
        gate.hold(m_tree.root);
        m_window->addFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));
        m_window->clearPlaylist();
        QVERIFY(holdmpv::untilIdle(*player));   // so does its report of that

        holdmpv::BeforeNextFile hold(*player);
        m_window->undoClear();
        QVERIFY(hold.reached());
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->count() > 1, 10000);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);

        LoadsSince loads(*player);
        hold.release();
        QVERIFY(loads.spy().wait(10000));
        QCOMPARE(loads.spy().first().first().toString(), a);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a}) + m_tree.expected);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QVERIFY(loads.onlyOnceAfterReading(a));
        QCOMPARE(player->currentFile(), a);
    }

    void movingTheLastFileAddedWhileReadingKeepsTheFolderTogether()
    {
        // The folder is dropped between A and B; its last file found so far
        // is dragged to the top. The rest of the folder stays with the
        // folder, not with the file that was moved.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        const QStringList folder = m_tree.expected;
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        emit m_window->playlistPanel()->pathsDropped({m_tree.root}, 1);
        QTRY_VERIFY(m_window->isReadingFolders());   // the drop is handled on the next turn of the loop
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE(m_window->playlist()->count(), 2 + 13);
        QCOMPARE(m_window->playlist()->fileAt(13), folder.at(12));
        m_window->playlist()->move({13}, 0);
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(),
                 QStringList({folder.at(12), a}) + folder.mid(0, 12) + folder.mid(13) + QStringList({b}));
        QCOMPARE(m_window->playlist()->current(), a);
    }

    void deletingTheLastFileAddedWhileReadingKeepsTheFolderTogether()
    {
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        const QStringList folder = m_tree.expected;
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        emit m_window->playlistPanel()->pathsDropped({m_tree.root}, 1);
        QTRY_VERIFY(m_window->isReadingFolders());   // the drop is handled on the next turn of the loop
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE(m_window->playlist()->count(), 2 + 13);
        m_window->playlist()->remove({13});
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a}) + folder.mid(0, 12) + folder.mid(13) + QStringList({b}));
    }

    void movingAnotherOfItsFilesOrDroppingBetweenKeepsTheFolderTogether()
    {
        // The folder is dropped between A and B. While it is read, its
        // next-to-last file found is dragged to the top, and a file is
        // dropped just before its last one. The rest still follows the
        // folder's last file.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        const QString f = kData + QStringLiteral("/tone.opus");
        const QStringList folder = m_tree.expected;
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        emit m_window->playlistPanel()->pathsDropped({m_tree.root}, 1);
        QTRY_VERIFY(m_window->isReadingFolders());
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE(m_window->playlist()->count(), 2 + 13);
        QCOMPARE(m_window->playlist()->fileAt(12), folder.at(11));
        m_window->playlist()->move({12}, 0);   // A is now at row 1, the folder's last at row 13
        emit m_window->playlistPanel()->pathsDropped({f}, 13);
        QTRY_COMPARE(m_window->playlist()->count(), 2 + 13 + 1);
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(),
                 QStringList({folder.at(11), a}) + folder.mid(0, 11) + QStringList({f}) + folder.mid(12)
                     + QStringList({b}));
    }

    void aFileAddedAfterAFolderWithNothingToPlayStillPlays()
    {
        // Nothing plays; a folder is added, then a file while it is read:
        // the folder plays first if it has anything, and if it hasn't,
        // the file plays.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString empty = tmp.path() + QStringLiteral("/Notes");
        QVERIFY(makeFile(empty + QStringLiteral("/readme.txt")));
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        DriveGate gate;
        gate.hold(empty);
        m_window->addFiles({empty});
        QVERIFY(gate.waitUntilHeldAt(empty));
        m_window->addFiles({a});
        QCOMPARE(m_window->playlist()->files(), QStringList({a}));
        // Not started: the folder may come first. (Asked by what the
        // window shows as playing, set as a file is asked for; the
        // player's own file name comes only once mpv has loaded it.)
        QCOMPARE(m_window->controls()->nowPlaying(), QString());
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
    }

    void filesDroppedWhileReadingJoinAtOnce()
    {
        // A plays; the big folder is added and its reading hangs. A file
        // dropped on "Play now" plays at once, right after A, whether the
        // folder has shown anything yet or not; one dropped on "Add to
        // playlist" shows at once. The folder still lands in one piece,
        // after what plays now and before the file added after it.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString added = kData + QStringLiteral("/tone.opus");
        const QString now = kData + QStringLiteral("/clip_160x90.mp4");
        const QString now2 = kData + QStringLiteral("/color_160x90.mp4");
        m_window->openFiles({a});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(m_tree.root);
        gate.hold(extras);
        m_window->addFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));

        // Nothing of the folder shows yet.
        dropAt({now}, 0.25);     // left half: "Play now"
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), now, 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, now}));
        gate.release(m_tree.root);
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE(m_window->playlist()->count(), 2 + 13);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, now}) + m_tree.expected.mid(0, 13));

        dropAt({added}, 0.75);   // right half: "Add to playlist"
        QTRY_COMPARE(m_window->playlist()->files(),
                     QStringList({a, now}) + m_tree.expected.mid(0, 13) + QStringList({added}));
        QCOMPARE(m_window->player()->currentFile(), now);

        // Its first files show now.
        dropAt({now2}, 0.25);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), now2, 10000);
        QCOMPARE(m_window->playlist()->fileAt(2), now2);
        QVERIFY(m_window->isReadingFolders());

        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, now, now2}) + m_tree.expected + QStringList({added}));
        QCOMPARE(m_window->playlist()->current(), now2);
    }

    void filmDroppedWithItsSubtitlesWhileReadingPlaysAtOnce()
    {
        // As above, with the film's .srt dropped beside it, as one drags a
        // film and its subtitles from a file manager: it plays at once, and
        // the subtitles don't join the list, while the folder still reads.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString now = kData + QStringLiteral("/clip_160x90.mp4");
        QTemporaryDir side;
        QVERIFY(side.isValid());
        const QString srt = side.path() + QStringLiteral("/clip_160x90.srt");
        {
            QFile f(srt);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("1\n00:00:00,000 --> 00:00:01,000\nhi\n");
        }
        m_window->openFiles({a});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        DriveGate gate;
        gate.hold(m_tree.root);
        m_window->addFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));

        dropAt({now, srt}, 0.25);   // left half: "Play now"
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), now, 5000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, now}));
        QVERIFY(m_window->isReadingFolders());

        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, now}) + m_tree.expected);
    }

    void filesAddedBeforeAFolderShowsKeepTheOrderMade()
    {
        // A plays, B is next. The big folder is dropped between them and
        // its reading hangs before anything shows; x, then y, are dropped
        // at the same place: they go after the folder, in the order made.
        // Then x is dragged to the top: the folder stays where it was
        // dropped, and doesn't follow x.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        const QString x = kData + QStringLiteral("/tone.opus");
        const QString y = kData + QStringLiteral("/tone.flac");
        DriveGate gate;
        gate.hold(m_tree.root);
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        emit m_window->playlistPanel()->pathsDropped({m_tree.root}, 1);
        QTRY_VERIFY(m_window->isReadingFolders());   // the drop is handled on the next turn of the loop
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));
        emit m_window->playlistPanel()->pathsDropped({x}, 1);
        QTRY_COMPARE(m_window->playlist()->count(), 3);
        emit m_window->playlistPanel()->pathsDropped({y}, 2);
        QTRY_COMPARE(m_window->playlist()->files(), QStringList({a, x, y, b}));
        m_window->playlist()->move({1}, 0);
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({x, a}) + m_tree.expected + QStringList({y, b}));
        QCOMPARE(m_window->playlist()->current(), a);
    }

    void undoAfterOpeningAFolderAndAddingAFileKeepsTheFolderWhole()
    {
        // Clear, open the big folder, which shows its first files and
        // hangs; add a file; Undo. The list comes back in front, the folder
        // stays whole and plays on, and the file stays after it.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString x = kData + QStringLiteral("/tone.opus");
        m_window->openFiles({a});
        m_window->clearPlaylist();
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(extras);
        m_window->openFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE(m_window->playlist()->count(), 13);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), m_tree.expected.first(), 10000);
        m_window->addFiles({x});
        QCOMPARE(m_window->playlist()->count(), 14);
        m_window->undoClear();
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a}) + m_tree.expected + QStringList({x}));
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QCOMPARE(m_window->player()->currentFile(), m_tree.expected.first());
    }

    void aFileDroppedElsewhereThanAFolderStillToComeStaysApart()
    {
        // A plays, B is next. The big folder is added at the end and hangs
        // before anything shows; x is dropped between A and B. The folder
        // still lands at the end, not beside x.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        const QString x = kData + QStringLiteral("/tone.opus");
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        DriveGate gate;
        gate.hold(m_tree.root);
        m_window->addFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));
        emit m_window->playlistPanel()->pathsDropped({x}, 1);
        QTRY_COMPARE(m_window->playlist()->files(), QStringList({a, x, b}));
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, x, b}) + m_tree.expected);
        QCOMPARE(m_window->playlist()->current(), a);
    }

    void aFileDroppedAtARowWhileAFolderAddsRowsLandsThere()
    {
        // A plays, then B and C. The big folder is dropped between A and B;
        // its first files are found and on their way to the list when x is
        // dropped between B and C. x lands between B and C, where it was
        // dropped, not among the rows the folder added above it meanwhile.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        const QString c = kData + QStringLiteral("/color_160x90.mp4");
        const QString x = kData + QStringLiteral("/tone.opus");
        m_window->openFiles({a, b, c});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(m_tree.root);
        gate.hold(extras);
        emit m_window->playlistPanel()->pathsDropped({m_tree.root}, 1);
        QTRY_VERIFY(m_window->isReadingFolders());   // the drop is handled on the next turn of the loop
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));
        // The folder's first 13 files are posted to the window, not yet in
        // the list; x is dropped in that same moment.
        gate.release(m_tree.root);
        QVERIFY(gate.waitUntilHeldAt(extras));
        QCOMPARE(m_window->playlist()->files(), QStringList({a, b, c}));
        emit m_window->playlistPanel()->pathsDropped({x}, 2);
        QTRY_COMPARE(m_window->playlist()->count(), 3 + 13 + 1);
        QCOMPARE(m_window->playlist()->files(), QStringList({a}) + m_tree.expected.mid(0, 13) + QStringList({b, x, c}));
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a}) + m_tree.expected + QStringList({b, x, c}));
        QCOMPARE(m_window->playlist()->current(), a);
    }

    void aFileDroppedBelowTheLastRowWhileAFolderAddsRowsLandsLast()
    {
        // A plays, then B. The big folder is dropped between A and B; its
        // first files are found and on their way to the list when x is
        // dropped below the last row. x lands at the very end, after B, not
        // among the rows the folder added above it meanwhile.
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        const QString x = kData + QStringLiteral("/tone.opus");
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        DriveGate gate;
        const QString extras = m_tree.root + QStringLiteral("/Extras");
        gate.hold(m_tree.root);
        gate.hold(extras);
        emit m_window->playlistPanel()->pathsDropped({m_tree.root}, 1);
        QTRY_VERIFY(m_window->isReadingFolders());   // the drop is handled on the next turn of the loop
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));
        // The folder's first 13 files are posted to the window, not yet in
        // the list; x is dropped below the last row in that same moment.
        gate.release(m_tree.root);
        QVERIFY(gate.waitUntilHeldAt(extras));
        QCOMPARE(m_window->playlist()->files(), QStringList({a, b}));
        emit m_window->playlistPanel()->pathsDropped({x}, 2);
        QTRY_COMPARE(m_window->playlist()->count(), 2 + 13 + 1);
        QCOMPARE(m_window->playlist()->files(), QStringList({a}) + m_tree.expected.mid(0, 13) + QStringList({b, x}));
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a}) + m_tree.expected + QStringList({b, x}));
        QCOMPARE(m_window->playlist()->current(), a);
    }

    void playingGoesOnWhenTheOnlyFileEndsWhileReading()
    {
        // The only file found so far plays to its end while a subfolder is
        // still being read (held here until then); the next file found
        // must still play, and at once: a second subfolder is still held
        // then, so the reading is not over (on a slow drive the next file
        // must not wait for the whole folder to be read). The tests of the
        // folder's end alone let their file end.
        m_window->player()->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("no"));
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + QStringLiteral("/Mix");
        const QString first = root + QStringLiteral("/a.mp4");
        const QString next = root + QStringLiteral("/sub/b.mp4");
        QVERIFY(makeFile(first, kData + QStringLiteral("/h264_640x360.mp4")));   // 1 s
        QVERIFY(makeFile(next, kData + QStringLiteral("/clip_30s.mp4")));
        QVERIFY(makeFile(root + QStringLiteral("/zz/c.mp4"), kData + QStringLiteral("/clip_30s.mp4")));
        DriveGate gate;
        gate.hold(root + QStringLiteral("/sub"));
        gate.hold(root + QStringLiteral("/zz"));
        QSignalSpy ended(m_window->player(), &MpvPlayer::reachedEnd);
        m_window->openFiles({root});
        QVERIFY(gate.waitUntilHeldAt(root + QStringLiteral("/sub")));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), first, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 10000);
        QVERIFY(m_window->isReadingFolders());
        gate.release(root + QStringLiteral("/sub"));
        QVERIFY(gate.waitUntilHeldAt(root + QStringLiteral("/zz")));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), next, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QVERIFY(m_window->isReadingFolders());   // it did not wait for the end
        gate.releaseAll();
    }

    void playingGoesOnWhenTheReadingEndsWithNothingNew()
    {
        // The only file found so far has ended and the app waits for the
        // next one found; a file added meanwhile waits behind it. The last
        // subfolder holds nothing to play, so no file found starts: once the
        // reading ends, the added file must play.
        m_window->player()->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("no"));
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString root = tmp.path() + QStringLiteral("/Mix");
        const QString first = root + QStringLiteral("/a.mp4");
        const QString added = tmp.path() + QStringLiteral("/added.mp4");
        QVERIFY(makeFile(first, kData + QStringLiteral("/h264_640x360.mp4")));   // 1 s
        QVERIFY(makeFile(root + QStringLiteral("/sub/notes.txt")));
        QVERIFY(makeFile(added, kData + QStringLiteral("/clip_30s.mp4")));
        DriveGate gate;
        gate.hold(root + QStringLiteral("/sub"));
        QSignalSpy ended(m_window->player(), &MpvPlayer::reachedEnd);
        m_window->openFiles({root});
        QVERIFY(gate.waitUntilHeldAt(root + QStringLiteral("/sub")));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), first, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 10000);
        QVERIFY(m_window->isReadingFolders());
        m_window->addFiles({added});
        QCOMPARE(m_window->playlist()->count(), 2);
        QCOMPARE(m_window->playlist()->currentIndex(), 0);   // the folder's files come first
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), added, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QCOMPARE(m_window->playlist()->count(), 2);
    }

    // ----- A skip as the next film opens -----

    void aSkipAsTheNextFilmOpensDoesNotHoldTheWindow()
    {
        // Next, and Right at once: mpv is closing the one film and takes no
        // skip until the other is open. The window read its place as it was
        // told so, and stood still for 0.2 to 0.4 s: mpv, starting the next
        // film, waited for the window to draw. Here the drive holds the
        // closing until mpv has refused the skip, and mpv then stands still
        // for a second as the window hears of it: a window that asks mpv
        // anything there waits as long, on a busy computer or a quiet one.
        REQUIRE_SLOW_DRIVE();
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString film = share.filePath(QStringLiteral("seek_longgop.mp4"));
        QVERIFY(QFile::copy(kData + QStringLiteral("/seek_longgop.mp4"), film));
        const QString next = kData + QStringLiteral("/clip_30s_sound.mkv");
        MpvPlayer *player = m_window->player();
        m_window->openFiles({film, next});
        QVERIFY(untilLoaded(*player, film));
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0, 10000);
        holdmpv::LateToCommands late(*player);
        slowdrive::Scope slow;
        slowdrive::holdClosing(share.path(), 10000);
        m_window->playNext();
        QTRY_VERIFY_WITH_TIMEOUT(slowdrive::closingHeld(), 10000);
        player->seekRelative(5, true);
        QVERIFY(player->isSeeking());
        QVERIFY(holdmpv::untilTaken(*player));   // refused, which the window hasn't heard yet
        QVERIFY(late.hold(1000));
        QElapsedTimer clock;
        clock.start();
        QCoreApplication::processEvents();
        const qint64 ms = clock.elapsed();
        QVERIFY2(ms < 500, qPrintable(QStringLiteral("the window stood still for %1 ms").arg(ms)));
        // That refusal ends the skip: the film is still closing.
        QTRY_VERIFY_WITH_TIMEOUT(!player->isSeeking(), 10000);
        QVERIFY(slowdrive::closingHeld());
        slowdrive::letGo();
        QVERIFY(untilLoaded(*player, next));
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0, 10000);
    }

    // ----- A few files on a network drive that is slow to answer -----

    void aFilmOnASlowNetworkDriveDoesNotHoldTheWindow()
    {
        // One film opened from a network drive that takes 0.3 s to answer
        // each look at it (a NAS waking its disks, a share on busy Wi-Fi):
        // the window goes on answering while the drive is asked about it,
        // then the film joins the list and plays. The window's own thread
        // never looks at the drive, also once the film plays (the drive
        // stays slow throughout: mpv opens it on a thread of its own).
        REQUIRE_SLOW_DRIVE();
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString film = share.path() + QStringLiteral("/Films/Big Film (1080p).mp4");
        QVERIFY(makeFile(film, kData + QStringLiteral("/clip_30s.mp4")));
        slowdrive::Scope drive;
        slowdrive::slowDown(share.path(), kSlowLookMs);
        StallMeter stall;
        stall.leaveOutComposing(m_window->findChild<MpvVideoWidget *>());
        stall.start();
        m_window->openFiles({film});
        stall.tick();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->files() == QStringList({film})
                                     && m_window->player()->requestedFile() == film,
                                 20000);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), film, 20000);
        QTest::qWait(500);
        stall.tick();
        stall.stop();
        const int onWindow = slowdrive::looksOnMainThread();
        QVERIFY(slowdrive::looks() > 0);
        report(QStringLiteral("a film on a slow drive: the window stopped answering for %1 ms at most "
                              "(%2 ms with waits for a CPU)").arg(stall.longest()).arg(stall.longestWall()));
        QCOMPARE(onWindow, 0);
        checkNetworkStall(stall);
    }

    void aFileThatFailsOnASlowNetworkDriveDoesNotHoldTheWindow_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::newRow("gone") << QStringLiteral("gone");
        QTest::newRow("gone, and the next with it") << QStringLiteral("two gone");
        QTest::newRow("damaged") << QStringLiteral("damaged");
    }
    void aFileThatFailsOnASlowNetworkDriveDoesNotHoldTheWindow()
    {
        // A plays; the next episodes are on a network drive that is slow to
        // answer, and one is gone (deleted, or its server dropped) or
        // damaged. Next: the episode fails, and the window goes on
        // answering while the drive is asked why (MpvPlayer::failLoad());
        // then the episode is marked with the reason, as on a local disk, a
        // second gone episode right after it is passed over with it, and B,
        // after them, plays. The window's own thread never looks at the
        // drive.
        QFETCH(QString, kind);
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString e2 = share.path() + QStringLiteral("/Show/Show S01E02.mp4");
        const QString e3 = share.path() + QStringLiteral("/Show/Show S01E03.mp4");
        QVERIFY(makeFile(e2, b));
        QVERIFY(makeFile(e3, b));
        const bool two = kind == QLatin1String("two gone");
        const QStringList list = two ? QStringList({a, e2, e3, b}) : QStringList({a, e2, b});
        m_window->openFiles(list);
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), list, 10000);
        QVERIFY(untilLoaded(*m_window->player(), a));
        const QString reason = MpvPlayer::goneReason();
        if (kind == QLatin1String("damaged")) {
            // A download that stopped and kept its name: not a video.
            QFile file(e2);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(file.write(QByteArray(64 * 1024, 'x')) == 64 * 1024);
            file.close();
        } else {
            QVERIFY(QFile::remove(e2));
            if (two)
                QVERIFY(QFile::remove(e3));
        }
        QSignalSpy failed(m_window->player(), &MpvPlayer::loadFailed);
        slowdrive::Scope drive;
        slowdrive::slowDown(share.path(), kSlowLookMs);
        StallMeter stall;
        stall.leaveOutComposing(m_window->findChild<MpvVideoWidget *>());
        stall.start();
        m_window->playNext();
        stall.tick();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), b, 20000);
        stall.tick();
        stall.stop();
        const int onWindow = slowdrive::looksOnMainThread();
        QVERIFY(slowdrive::looks() > 0);
        slowdrive::reset();
        report(QStringLiteral("a file that fails on a slow drive (%1): the window stopped answering for %2 ms "
                              "at most (%3 ms with waits for a CPU)")
                   .arg(kind).arg(stall.longest()).arg(stall.longestWall()));
        QCOMPARE(failed.count(), 1);   // mpv was asked for the first only
        QCOMPARE(failed.first().at(0).toString(), e2);
        if (kind == QLatin1String("damaged")) {
            // Not called gone: the drive answered that it is there.
            QVERIFY2(failed.first().at(1).toString() != MpvPlayer::goneReason(),
                     qPrintable(failed.first().at(1).toString()));
            QVERIFY2(!m_window->playlist()->failureOf(e2).isEmpty(), "the damaged episode is not marked");
        } else {
            QCOMPARE(failed.first().at(1).toString(), reason);
            QCOMPARE(m_window->playlist()->failureOf(e2), reason);
        }
        if (two)
            QCOMPARE(m_window->playlist()->failureOf(e3), MpvPlayer::goneReason());
        QCOMPARE(m_window->playlist()->current(), b);
        QCOMPARE(onWindow, 0);
        checkNetworkStall(stall);
    }

    void theLastFileFailingOnASlowNetworkDriveSaysSoOnScreen_data()
    {
        QTest::addColumn<bool>("gone");
        QTest::newRow("gone") << true;
        QTest::newRow("damaged") << false;
    }
    void theLastFileFailingOnASlowNetworkDriveSaysSoOnScreen()
    {
        // A plays; the last file of the list, on a network drive that is
        // slow to answer, is gone or damaged. Next: it fails, and mpv is
        // idle long before the drive has said why. Once it has, the list is
        // over: the window says which file couldn't be played and why, with
        // the list still there, as on a local disk, not a black picture with
        // the last file's name.
        QFETCH(bool, gone);
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString last = share.path() + QStringLiteral("/Show/Show S01E02.mp4");
        QVERIFY(makeFile(last, kData + QStringLiteral("/clip_160x90.mp4")));
        m_window->openFiles({a, last});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), QStringList({a, last}), 10000);
        QVERIFY(untilLoaded(*m_window->player(), a));
        auto *empty = m_window->findChild<EmptyState *>();
        QVERIFY(empty);
        QVERIFY(!empty->isVisible());
        if (gone) {
            QVERIFY(QFile::remove(last));
        } else {
            QFile file(last);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(file.write(QByteArray(64 * 1024, 'x')) == 64 * 1024);
        }
        QSignalSpy failed(m_window->player(), &MpvPlayer::loadFailed);
        slowdrive::Scope drive;
        slowdrive::slowDown(share.path(), kSlowLookMs);
        m_window->playNext();
        QTRY_VERIFY_WITH_TIMEOUT(failed.count() == 1, 20000);
        slowdrive::reset();
        QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible(), 5000);
        QVERIFY(m_window->player()->isIdle());
        QCOMPARE(m_window->windowTitle(), QStringLiteral("Video Player"));
        QVERIFY(!m_window->playlist()->failureOf(last).isEmpty());
        auto *title = empty->findChild<QLabel *>(QStringLiteral("EmptyHintTitle"));
        QVERIFY(title);
        QCOMPARE(title->text(), QStringLiteral("Can't play Show S01E02.mp4"));
    }

    void aFileSlowToStartDoesNotShowTheOneBeforeOnScreen_data()
    {
        QTest::addColumn<bool>("damaged");
        QTest::newRow("plays") << false;
        QTest::newRow("damaged, last") << true;
    }
    void aFileSlowToStartDoesNotShowTheOneBeforeOnScreen()
    {
        // A starts, and Next is pressed before its picture is shown (at
        // once, or on a busy computer); the next file, the last, is on a
        // network drive that takes a second and more to answer (a NAS
        // waking its disks). While mpv opens it, longer than the window
        // waits for a new file's picture (0.6 s), the screen must not give
        // A's name as if A played on as sound alone (the card an audio file
        // gets): it stays as it was, as while any file starts, until the
        // file plays, or, damaged, until the list stops and says it can't
        // be played. That card stood until a moment after the failure was
        // known, so a look at the screen then read A's name.
        QFETCH(bool, damaged);
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/chirp_30s.mp4");   // picture and sound
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString last = share.path() + QStringLiteral("/Show/Show S01E02.mp4");
        QVERIFY(makeFile(last, kData + QStringLiteral("/clip_160x90.mp4")));
        if (damaged) {
            QFile file(last);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(file.write(QByteArray(64 * 1024, 'x')) == 64 * 1024);
        }
        MpvPlayer *player = m_window->player();
        auto *empty = m_window->findChild<EmptyState *>();
        QVERIFY(empty);
        auto *title = empty->findChild<QLabel *>(QStringLiteral("EmptyHintTitle"));
        QVERIFY(title);
        // What the screen says, each time it changes, from Next on: a
        // title, or nothing (the video area, black while a file starts).
        QStringList shown;
        const auto look = [&] {
            const QString now = empty->isVisible() ? title->text() : QStringLiteral("(no card)");
            if (shown.isEmpty() || shown.last() != now)
                shown.append(now);
        };
        QTimer watch;
        watch.setInterval(5);
        connect(&watch, &QTimer::timeout, this, look);
        slowdrive::Scope drive;
        bool pressed = false;
        bool hadPicture = false;
        // Next, the moment A has loaded, with its picture not shown yet. On
        // a busy computer mpv may not have set up its picture by the time
        // it hears of Next, and then never does: A's video is switched off
        // here for that, and on again for the next file.
        player->setMpvProperty(QStringLiteral("vid"), QStringLiteral("no"));
        const QMetaObject::Connection next = connect(player, &MpvPlayer::fileLoaded, this, [&](const QString &path) {
            if (pressed || !holdmpv::sameFile(path, a))
                return;
            pressed = true;
            hadPicture = player->videoSize().isValid();
            slowdrive::hold(share.path(), kHeldLookMs);
            m_window->playNext();
            player->setMpvProperty(QStringLiteral("vid"), QStringLiteral("auto"));
            look();
            watch.start();
        });
        m_window->openFiles({a, last});
        QTRY_VERIFY_WITH_TIMEOUT(pressed, 10000);
        disconnect(next);
        QVERIFY(!hadPicture);
        QVERIFY(slowdrive::waitUntilHeld());
        // Past the window's wait for a picture, with mpv still opening the
        // file.
        QTest::qWait(1200);
        QVERIFY(!player->isIdle());
        slowdrive::letGo();
        if (damaged) {
            QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible() && title->text() == QStringLiteral("Can't play Show S01E02.mp4"),
                                     10000);
        } else {
            QVERIFY(untilLoaded(*player, last));
            QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 10000);
            QTest::qWait(700);   // past the wait for a picture again
        }
        look();
        watch.stop();
        slowdrive::reset();
        const QString screens = shown.join(QStringLiteral(" -> "));
        QVERIFY2(!shown.contains(QStringLiteral("chirp_30s.mp4")), qPrintable(screens));
        const QStringList expected = damaged ? QStringList({QStringLiteral("(no card)"), QStringLiteral("Can't play Show S01E02.mp4")})
                                             : QStringList({QStringLiteral("(no card)")});
        QVERIFY2(shown == expected, qPrintable(screens));
    }

    void aFileSlowToStartAfterAStopDoesNotShowTheOneBeforeOnScreen_data()
    {
        QTest::addColumn<QString>("way");   // how the person starts the slow file
        QTest::addColumn<bool>("sound");    // the slow file is of sound alone
        QTest::newRow("a row picked") << QStringLiteral("row") << false;
        QTest::newRow("Play pressed") << QStringLiteral("play") << false;
        QTest::newRow("Open Files") << QStringLiteral("open") << false;
        QTest::newRow("dropped on the list") << QStringLiteral("drop") << false;
        QTest::newRow("folder opened") << QStringLiteral("folder") << false;
        QTest::newRow("Clear, then Open Files") << QStringLiteral("clear") << false;
        QTest::newRow("Next, from a sound file") << QStringLiteral("next") << false;
        QTest::newRow("a row picked, a slow sound file") << QStringLiteral("row") << true;
        QTest::newRow("Next, to a slow sound file") << QStringLiteral("next") << true;
    }
    void aFileSlowToStartAfterAStopDoesNotShowTheOneBeforeOnScreen()
    {
        // The list stopped: its last file, damaged, couldn't be played,
        // after a file of sound alone (A) had played. The person starts a
        // file on a network drive that takes a second and more to answer (a
        // NAS waking its disks): a row picked, Play, Open Files, a drop, a
        // folder opened, or the list cleared first. While mpv opens it,
        // longer than the window waits for a new file's picture (0.6 s),
        // the screen must not give A's name as if A played as sound alone
        // (the card an audio file gets). mpv leaves its idle state as soon
        // as it starts on the file, before the file has loaded, and the name
        // it last loaded is still A's. The same while Next goes from A,
        // playing as sound, to the slow file: A's card goes, as A has. A
        // slow file of sound alone gets its own card once it plays.
        REQUIRE_SLOW_DRIVE();
        QFETCH(QString, way);
        QFETCH(bool, sound);
        const QString a = kData + QStringLiteral("/chirp_30s.mp4");   // picture and sound
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString slow = share.path() + (sound ? QStringLiteral("/Show/Show S01E02.opus") : QStringLiteral("/Show/Show S01E02.mp4"));
        QVERIFY(makeFile(slow, kData + (sound ? QStringLiteral("/tone.opus") : QStringLiteral("/clip_160x90.mp4"))));
        const QString dropped = share.path() + QStringLiteral("/More/Show S01E03.mp4");
        QVERIFY(makeFile(dropped, kData + QStringLiteral("/clip_160x90.mp4")));
        QTemporaryDir local;
        QVERIFY(local.isValid());
        const QString bad = local.path() + QStringLiteral("/bad.mp4");
        {
            QFile file(bad);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write(QByteArray(64 * 1024, 'x')) == 64 * 1024);
        }
        MpvPlayer *player = m_window->player();
        auto *empty = m_window->findChild<EmptyState *>();
        QVERIFY(empty);
        auto *title = empty->findChild<QLabel *>(QStringLiteral("EmptyHintTitle"));
        QVERIFY(title);
        const QString aCard = QStringLiteral("chirp_30s.mp4");
        const bool next = way == QLatin1String("next");
        if (next) {
            // A plays as sound alone, and shows as such.
            player->setMpvProperty(QStringLiteral("vid"), QStringLiteral("no"));
            m_window->openFiles({a, slow});
            QVERIFY(untilLoaded(*player, a));
            QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible() && title->text() == aCard, 5000);
        } else {
            // The slow file plays from a drive that answers at once yet,
            // then A as sound alone, then the damaged file, the last.
            m_window->openFiles({slow, a, bad});
            QVERIFY(untilLoaded(*player, slow));
            player->setMpvProperty(QStringLiteral("vid"), QStringLiteral("no"));
            m_window->playRow(1);
            QVERIFY(untilLoaded(*player, a));
            m_window->playRow(2);
            QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible() && title->text() == QStringLiteral("Can't play bad.mp4"),
                                     10000);
            QVERIFY(player->isIdle());
            QCOMPARE(player->currentFile(), a);   // mpv's last loaded file
            player->setMpvProperty(QStringLiteral("vid"), QStringLiteral("auto"));
            if (way == QLatin1String("clear")) {
                m_window->clearPlaylist();
                QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible() && title->text() == QStringLiteral("Drop videos or a folder here"),
                                         5000);
            }
        }
        // What the screen says, each time it changes, from the start on: a
        // title, or nothing (the video area, black while a file starts).
        // And the window's title, each time it changes.
        QStringList shown;
        QStringList titles;
        const auto look = [&] {
            const QString now = empty->isVisible() ? title->text() : QStringLiteral("(no card)");
            if (shown.isEmpty() || shown.last() != now)
                shown.append(now);
            if (titles.isEmpty() || titles.last() != m_window->windowTitle())
                titles.append(m_window->windowTitle());
        };
        QTimer watch;
        watch.setInterval(5);
        connect(&watch, &QTimer::timeout, this, look);
        slowdrive::Scope drive;
        // The drive hangs from the moment the slow file is the list's
        // current one, just before mpv is asked for it: the window's own
        // looks at the file, to add it, answer at once.
        const QString starting = way == QLatin1String("drop") ? dropped : slow;
        bool held = false;
        const QMetaObject::Connection hold = connect(m_window->playlist(), &Playlist::currentIndexChanged, this, [&] {
            if (held || m_window->playlist()->current() != starting)
                return;
            held = true;
            slowdrive::hold(share.path(), kHeldLookMs);
        });
        look();
        watch.start();
        if (way == QLatin1String("row")) {
            m_window->playRow(0);
        } else if (way == QLatin1String("play")) {
            m_window->togglePlayPause();   // the list from its first file
        } else if (way == QLatin1String("open") || way == QLatin1String("clear")) {
            m_window->openFiles({slow});
        } else if (way == QLatin1String("drop")) {
            m_window->addFiles({dropped});   // nothing plays: it starts
        } else if (way == QLatin1String("folder")) {
            m_window->openFiles({share.path() + QStringLiteral("/Show")});
        } else {
            m_window->playNext();
            player->setMpvProperty(QStringLiteral("vid"), QStringLiteral("auto"));
        }
        QTRY_VERIFY_WITH_TIMEOUT(held, 10000);
        disconnect(hold);
        QVERIFY(slowdrive::waitUntilHeld());
        // mpv opens the file: A's card, if it showed, went as the file was
        // asked for, not only once the window stops waiting for a picture.
        look();
        QVERIFY2(shown.last() != aCard, qPrintable(shown.join(QStringLiteral(" -> "))));
        // Past the window's wait for a picture, with mpv still opening the
        // file.
        QTest::qWait(1200);
        look();
        const bool opening = !player->isIdle();
        const QString meanwhile = shown.last();
        // Past the wait for a picture again: the window waits 0.6 s from the
        // load before it shows a sound file's card. A timer of the test's
        // own, 0.7 s from the same load and on the same thread, measures
        // that, not the wall clock: Qt runs the window's timer, due first,
        // before this one, however late a busy machine lets the thread run.
        // A plain 0.7 s wait could end, after a stretch with no CPU for the
        // thread, before the window's timer had its turn.
        QTimer pastPictureWait;
        pastPictureWait.setSingleShot(true);
        pastPictureWait.setTimerType(Qt::PreciseTimer);
        pastPictureWait.setInterval(700);
        bool past = false;
        QString atPast;   // what the screen said then
        connect(&pastPictureWait, &QTimer::timeout, this, [&] {
            look();
            atPast = shown.last();
            past = true;
        });
        // After the window's own handler (connected first): its wait has
        // started.
        connect(player, &MpvPlayer::fileLoaded, &pastPictureWait, [&](const QString &path) {
            if (!past && !pastPictureWait.isActive() && holdmpv::sameFile(path, starting))
                pastPictureWait.start();
        });
        slowdrive::letGo();
        QVERIFY(untilLoaded(*player, starting));
        if (!sound)
            QTRY_VERIFY_WITH_TIMEOUT(player->videoSize().isValid(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(past, 10000);
        if (!sound)
            QTest::qWait(700);   // and past it from the picture on
        look();
        watch.stop();
        slowdrive::reset();
        const QString screens = shown.join(QStringLiteral(" -> "));
        const QString titlesSeen = titles.join(QStringLiteral(" -> "));
        qInfo("%s: %s | %s", qPrintable(way), qPrintable(screens), qPrintable(titlesSeen));
        QVERIFY2(!shown.mid(1).contains(aCard), qPrintable(screens));
        const QString own = sound ? QFileInfo(starting).fileName() : QStringLiteral("(no card)");
        QVERIFY2(atPast == own, qPrintable(atPast + QStringLiteral(" at 0.7 s; ") + screens));
        QVERIFY2(shown.last() == own, qPrintable(screens));
        // While it opens: black, as while any file starts (A's card, from
        // before Next, gone too). But Next from a file shown as sound alone
        // to a song by its name: that song's own card, at once, as from one
        // song to the next in a folder of them (the walk of 18 December:
        // black there for 0.9 s at each song looked broken), never A's.
        const QString opensAs = next && sound ? QFileInfo(starting).fileName() : QStringLiteral("(no card)");
        QVERIFY2(meanwhile == opensAs, qPrintable(screens));
        // The title names A only while A is what played last (Next from
        // it); after a stop it said "Video Player", and never A again.
        const QString aTitle = QStringLiteral("chirp_30s.mp4 — Video Player");
        QVERIFY2(!(next ? titles.mid(1) : titles).contains(aTitle), qPrintable(titlesSeen));
        QVERIFY2(titles.last() == QFileInfo(starting).fileName() + QStringLiteral(" — Video Player"), qPrintable(titlesSeen));
        // The race this is for: mpv was out of its idle state, opening the
        // file, past the wait for a picture.
        QVERIFY(opening);
    }

    void aLateFailureIsNotReportedOverANewList()
    {
        // A plays; the next file, on a network drive that is slow to
        // answer, is gone. Next: it fails, and while the drive is asked
        // why, a new list is opened, from the local disk. The drive's late
        // answer says nothing of the new list: no "Can't play" shows over
        // it, and a scripted run (--exit-on-end) whose new list all played
        // ends with 0, not 1.
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString gone = share.path() + QStringLiteral("/Show/Show S01E02.mp4");
        QVERIFY(makeFile(gone, kData + QStringLiteral("/clip_160x90.mp4")));
        QTemporaryDir local;
        QVERIFY(local.isValid());
        const QString film = local.path() + QStringLiteral("/New List/Film.mp4");
        QVERIFY(makeFile(film, a));
        m_window->openFiles({a, gone});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), QStringList({a, gone}), 10000);
        MpvPlayer *player = m_window->player();
        QVERIFY(untilLoaded(*player, a));
        QVERIFY(QFile::remove(gone));
        player->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("no"));   // the new list ends
        QSignalSpy log(player, &MpvPlayer::logMessage);
        QSignalSpy failed(player, &MpvPlayer::loadFailed);
        slowdrive::Scope drive;
        slowdrive::slowDown(share.path(), kSlowLookMs);
        m_window->playNext();
        // mpv's own word that it couldn't open it: the drive is asked why now.
        QTRY_VERIFY_WITH_TIMEOUT(std::any_of(log.cbegin(), log.cend(),
                                             [](const QList<QVariant> &args) {
                                                 return args.at(1).toString().contains(QLatin1String("Failed to open"));
                                             }),
                                 20000);
        QCOMPARE(failed.count(), 0);
        m_window->setExitOnEnd(true);
        const auto exitOff = qScopeGuard([this] { m_window->setExitOnEnd(false); });
        m_window->openFiles({film});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), QStringList({film}), 10000);
        QVERIFY(untilLoaded(*player, film));
        // Well past the drive's answer (one look at the file, 0.3 s).
        QTest::qWait(3 * kSlowLookMs);
        QCOMPARE(failed.count(), 0);
        QVERIFY2(!m_window->controls()->message().contains(QLatin1String("Can't play")),
                 qPrintable(m_window->controls()->message()));
        QVERIFY(m_window->playlist()->failureOf(film).isEmpty());
        // The new list plays to its end: the scripted run's exit, and its code.
        QTimer giveUp;
        giveUp.setSingleShot(true);
        connect(&giveUp, &QTimer::timeout, qApp, [] { QApplication::exit(99); });
        giveUp.start(20000);
        player->seek(29.5);
        const int code = QApplication::exec();
        giveUp.stop();
        QCOMPARE(code, 0);
        QCOMPARE(failed.count(), 0);
    }

    void filesOnASlowNetworkDriveJoinInTheOrderMade()
    {
        // A plays. Two episodes on a drive that hangs are dropped on "Add
        // to playlist", then a song from the local disk is added: the song
        // joins at once, A playing on. Once the drive answers, the episodes
        // join in name order, before the song, as they were dropped first.
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString song = kData + QStringLiteral("/tone.opus");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString e1 = share.path() + QStringLiteral("/Show/Show S01E01.mkv");
        const QString e2 = share.path() + QStringLiteral("/Show/Show S01E02.mp4");
        QVERIFY(makeFile(e1, kData + QStringLiteral("/hevc10_160x90.mkv")));
        QVERIFY(makeFile(e2, kData + QStringLiteral("/clip_160x90.mp4")));
        m_window->openFiles({a});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        slowdrive::Scope drive;
        slowdrive::hold(share.path(), kHeldLookMs);
        StallMeter stall;
        stall.leaveOutComposing(m_window->findChild<MpvVideoWidget *>());
        stall.start();
        dropAt({e2, e1}, 0.75);   // right half: "Add to playlist"; handled on the next turn of the loop
        QTRY_VERIFY(slowdrive::waitUntilHeld(0));
        stall.tick();
        m_window->addFiles({song});
        stall.tick();
        QCOMPARE(m_window->playlist()->files(), QStringList({a, song}));
        QVERIFY(m_window->isReadingFolders());
        QTest::qWait(300);
        QCOMPARE(m_window->player()->currentFile(), a);
        slowdrive::letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        stall.tick();
        stall.stop();
        QCOMPARE(m_window->playlist()->files(), QStringList({a, e1, e2, song}));
        QCOMPARE(m_window->playlist()->current(), a);
        QCOMPARE(slowdrive::looksOnMainThread(), 0);
        checkNetworkStall(stall);
    }

    void aFilmOnASlowNetworkDriveFromAnotherStartPlaysNow()
    {
        // A plays, B is next. A later start of the app (a double-click in
        // Explorer or Finder) hands over a film on a drive that hangs: A
        // plays on meanwhile; once the drive answers, the film plays, right
        // after A, and B is still next.
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString film = share.path() + QStringLiteral("/Film.mkv");
        QVERIFY(makeFile(film, kData + QStringLiteral("/hevc10_160x90.mkv")));
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        slowdrive::Scope drive;
        slowdrive::hold(share.path(), kHeldLookMs);
        StallMeter stall;
        stall.leaveOutComposing(m_window->findChild<MpvVideoWidget *>());
        stall.start();
        m_window->openFromOutside({film}, FolderScan::Order::AsGiven);
        stall.tick();
        QVERIFY(slowdrive::waitUntilHeld());
        QCOMPARE(m_window->playlist()->files(), QStringList({a, b}));
        QTest::qWait(300);
        QCOMPARE(m_window->player()->currentFile(), a);
        slowdrive::letGo();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), film, 10000);
        stall.tick();
        stall.stop();
        QCOMPARE(m_window->playlist()->files(), QStringList({a, film, b}));
        QCOMPARE(m_window->playlist()->currentIndex(), 1);
        QCOMPARE(slowdrive::looksOnMainThread(), 0);
        checkNetworkStall(stall);
    }

    void aFilmAndItsSubtitlesOnASlowNetworkDrivePlayNowWhileAFolderIsRead()
    {
        // A plays; the big folder is added and its reading hangs. A film
        // and its subtitles, on a drive that is slow to answer, are dropped
        // on "Play now": once the drive answers, the film plays right after
        // A, without waiting for the folder; the subtitles aren't added.
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString film = share.path() + QStringLiteral("/Film.mkv");
        const QString subtitles = share.path() + QStringLiteral("/Film.srt");
        QVERIFY(makeFile(film, kData + QStringLiteral("/hevc10_160x90.mkv")));
        QVERIFY(makeFile(subtitles));
        m_window->openFiles({a});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        DriveGate gate;
        gate.hold(m_tree.root);
        m_window->addFiles({m_tree.root});
        QVERIFY(gate.waitUntilHeldAt(m_tree.root));
        slowdrive::Scope drive;
        slowdrive::slowDown(share.path(), kSlowLookMs);
        StallMeter stall;
        stall.leaveOutComposing(m_window->findChild<MpvVideoWidget *>());
        stall.start();
        dropAt({subtitles, film}, 0.25);   // left half: "Play now"
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->requestedFile(), film, 20000);
        stall.tick();
        stall.stop();
        const int onWindow = slowdrive::looksOnMainThread();
        slowdrive::reset();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), film, 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, film}));
        QVERIFY(m_window->isReadingFolders());   // it did not wait for the folder
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, film}) + m_tree.expected);
        QCOMPARE(onWindow, 0);
        checkNetworkStall(stall);
    }

    void openingFromASlowNetworkDriveReplacesTheListOnceItAnswers()
    {
        // A plays. A film on a drive that hangs is opened in place of the
        // list, then a song added: A plays on until the drive answers; then
        // the film is the list and plays, and the song joins after it.
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString song = kData + QStringLiteral("/tone.opus");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString film = share.path() + QStringLiteral("/Film.mp4");
        QVERIFY(makeFile(film, kData + QStringLiteral("/clip_160x90.mp4")));
        m_window->openFiles({a});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        slowdrive::Scope drive;
        slowdrive::hold(share.path(), kHeldLookMs);
        m_window->openFiles({film});
        QVERIFY(slowdrive::waitUntilHeld());
        m_window->addFiles({song});
        QCOMPARE(m_window->playlist()->files(), QStringList({a}));   // the song waits for the list it joins
        QVERIFY(m_window->isReadingFolders());
        slowdrive::letGo();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), film, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({film, song}));
        QCOMPARE(m_window->playlist()->currentIndex(), 0);
        QCOMPARE(slowdrive::looksOnMainThread(), 0);
    }

    void aFolderNamedLikeAFilmOnASlowNetworkDriveIsRead()
    {
        // "Show.mkv" on a slow drive is a folder (a download that kept its
        // name): once the drive answers, its episodes play, in order, and
        // the window never waited for the drive.
        REQUIRE_SLOW_DRIVE();
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString folder = share.path() + QStringLiteral("/Show.mkv");
        const QString e1 = folder + QStringLiteral("/Episode 1.mp4");
        const QString e2 = folder + QStringLiteral("/Episode 2.mp4");
        QVERIFY(makeFile(e2, kData + QStringLiteral("/clip_160x90.mp4")));
        QVERIFY(makeFile(e1, kData + QStringLiteral("/clip_30s.mp4")));
        slowdrive::Scope drive;
        slowdrive::slowDown(share.path(), kSlowLookMs);
        StallMeter stall;
        stall.leaveOutComposing(m_window->findChild<MpvVideoWidget *>());
        stall.start();
        m_window->openFiles({folder});
        stall.tick();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 20000);
        stall.tick();
        stall.stop();
        const int onWindow = slowdrive::looksOnMainThread();
        slowdrive::reset();
        QCOMPARE(m_window->playlist()->files(), QStringList({e1, e2}));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), e1, 10000);
        QCOMPARE(onWindow, 0);
        checkNetworkStall(stall);
    }

    void aFolderNamedLikeANonMediaFileOnASlowNetworkDriveIsToldApartByTheReading()
    {
        // "Trip.bak" on a slow drive is a folder (a backup that kept its
        // name), dropped with notes.txt: the folder's episodes play, and
        // only notes.txt is said to be left out. Telling the folder from a
        // file named so takes a look at the drive: the reading makes it,
        // never the window (a look there would hold the window for as long
        // as the drive takes to answer). Counted, not timed: the window
        // makes no look at the drive at all.
        REQUIRE_SLOW_DRIVE();
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString folder = share.path() + QStringLiteral("/Trip.bak");
        const QString e1 = folder + QStringLiteral("/Episode 1.mp4");
        const QString e2 = folder + QStringLiteral("/Episode 2.mp4");
        QVERIFY(makeFile(e2, kData + QStringLiteral("/clip_160x90.mp4")));
        QVERIFY(makeFile(e1, kData + QStringLiteral("/clip_30s.mp4")));
        const QString notes = share.path() + QStringLiteral("/notes.txt");
        {
            QFile f(notes);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("not media") > 0);
        }
        slowdrive::Scope drive;
        slowdrive::slowDown(share.path(), kNotMediaLookMs);
        m_window->openFiles({folder, notes});
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 20000);
        const int onWindow = slowdrive::looksOnMainThread();
        slowdrive::reset();
        QCOMPARE(m_window->playlist()->files(), QStringList({e1, e2}));
        QVERIFY2(m_window->controls()->message().startsWith(QLatin1String("Left out notes.txt: not a video or audio file")),
                 qPrintable(m_window->controls()->message()));
        QCOMPARE(onWindow, 0);
    }

    void aStoppedReadingMakesNoMoreLooksForFilesThatCantPlay()
    {
        // Eight files that can't play (notes, a backup...) on a slow drive,
        // dropped with a folder of films: once the folder is read, the
        // reading looks at each of the eight again (a folder named like
        // such a file is read, not left out). The list is cleared during
        // the first of those looks: the reading stops there, and asks the
        // drive nothing more, as each look can take long on a network
        // drive. The folder is held (DriveGate) until the drive is held,
        // so only those last looks are counted.
        REQUIRE_SLOW_DRIVE();
        QTemporaryDir share;
        QVERIFY(share.isValid());
        QStringList paths;
        for (int i = 1; i <= 8; ++i) {
            const QString path = share.path() + QStringLiteral("/Notes %1.txt").arg(i);
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("not media") > 0);
            paths.append(path);
        }
        QTemporaryDir films;
        QVERIFY(films.isValid());
        const QString film = films.path() + QStringLiteral("/Film.mp4");
        QVERIFY(makeFile(film, kData + QStringLiteral("/clip_160x90.mp4")));
        paths.append(films.path());

        DriveGate gate;
        gate.hold(films.path());
        m_window->openFiles(paths);
        QVERIFY(gate.waitUntilHeldAt(films.path()));
        slowdrive::Scope drive;
        slowdrive::hold(share.path(), kHeldLookMs);
        gate.releaseAll();
        QVERIFY(slowdrive::waitUntilHeld());
        QCOMPARE(slowdrive::looks(), 1);
        QVERIFY(m_window->isReadingFolders());
        m_window->clearPlaylist();
        slowdrive::letGo();
        QVERIFY(FolderScan::waitForAllThreads(10000));
        QCOMPARE(slowdrive::looks(), 1);
        QCOMPARE(slowdrive::looksOnMainThread(), 0);
        QVERIFY(!m_window->isReadingFolders());
    }

    void undoAfterClearWhileReadingDoesNotTellOfFilesLeftOutAgain()
    {
        // A folder of films and notes.txt are opened; the list is cleared
        // while the folder is still read, and Undo reads the rest of it.
        // That reading skips the files already back, and with them the
        // look at what can't play: it says nothing of notes.txt, whose
        // message belonged to the reading that the Clear stopped.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString folder = dir.path() + QStringLiteral("/Films");
        const QString first = folder + QStringLiteral("/A.mp4");
        const QString extras = folder + QStringLiteral("/Extras");
        const QString later = extras + QStringLiteral("/B.mp4");
        QVERIFY(makeFile(first, kData + QStringLiteral("/clip_160x90.mp4")));
        QVERIFY(makeFile(later, kData + QStringLiteral("/clip_160x90.mp4")));
        const QString notes = dir.path() + QStringLiteral("/notes.txt");
        {
            QFile f(notes);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("not media") > 0);
        }
        DriveGate gate;
        gate.hold(extras);
        m_window->openFiles({folder, notes});
        QVERIFY(gate.waitUntilHeldAt(extras));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), QStringList({first}), 10000);
        QVERIFY(m_window->isReadingFolders());
        m_window->clearPlaylist();
        m_window->undoClear();
        QCOMPARE(m_window->playlist()->files(), QStringList({first}));
        QVERIFY(m_window->isReadingFolders());
        // Every message shown from here on, not only the last one.
        QStringList messages;
        const QMetaObject::Connection shown = connect(m_window->controls(), &ControlBar::attentionNeeded, this,
                [&messages, this] { messages.append(m_window->controls()->message()); });
        const auto stopListening = qScopeGuard([shown] { QObject::disconnect(shown); });
        gate.releaseAll();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({first, later}));
        const QString now = m_window->controls()->message();
        QVERIFY2(!now.contains(QLatin1String("Left out")), qPrintable(now));
        for (const QString &message : std::as_const(messages))
            QVERIFY2(!message.contains(QLatin1String("Left out")), qPrintable(message));
    }

    void undoAfterClearWhileASlowNetworkDriveIsAskedBringsTheFilmBack()
    {
        // A plays; a film on a drive that hangs is added, and the list is
        // cleared before the drive answers. Undo brings A back, playing on,
        // and the film after it once the drive answers.
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString film = share.path() + QStringLiteral("/Film.mp4");
        QVERIFY(makeFile(film, kData + QStringLiteral("/clip_160x90.mp4")));
        m_window->openFiles({a});
        QVERIFY(untilLoaded(*m_window->player(), a));
        slowdrive::Scope drive;
        slowdrive::hold(share.path(), kHeldLookMs);
        m_window->addFiles({film});
        QVERIFY(slowdrive::waitUntilHeld());
        QCOMPARE(m_window->playlist()->files(), QStringList({a}));
        m_window->clearPlaylist();
        QCOMPARE(m_window->playlist()->count(), 0);
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        m_window->undoClear();
        QCOMPARE(m_window->playlist()->files(), QStringList({a}));
        QVERIFY(loadedFirst(loaded, a));
        slowdrive::letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, film}));
        QCOMPARE(m_window->playlist()->current(), a);
        QCOMPARE(slowdrive::looksOnMainThread(), 0);
    }


    void lateAnswersOutOfOrderStillPlayTheFirstOpened()
    {
        // Nothing plays. Six episodes on a slow drive are added, then a
        // film from it, then a song from the local disk. The film's look
        // asks the drive fewer times than the episodes', so it answers
        // first. As on a local disk: the list is episodes, film, song, and
        // the first episode plays, as it was opened first (the start held
        // for it moves up to the film when the film goes in above the song).
        REQUIRE_SLOW_DRIVE();
        const QString song = kData + QStringLiteral("/tone.opus");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        QStringList episodes;
        for (int i = 1; i <= 6; ++i) {
            const QString episode = share.path() + QStringLiteral("/Show/Show S01E0%1.mp4").arg(i);
            QVERIFY(makeFile(episode, kData + QStringLiteral("/clip_160x90.mp4")));
            episodes << episode;
        }
        const QString film = share.path() + QStringLiteral("/Films/Film.mp4");
        QVERIFY(makeFile(film, kData + QStringLiteral("/clip_30s.mp4")));
        QCOMPARE(m_window->playlist()->count(), 0);
        slowdrive::Scope drive;
        slowdrive::slowDown(share.path(), kOutOfOrderLookMs);
        m_window->addFiles(episodes);
        m_window->addFiles({film});
        m_window->addFiles({song});
        QVERIFY(m_window->isReadingFolders());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 30000);
        slowdrive::reset();
        QCOMPARE(m_window->playlist()->files(), episodes + QStringList({film, song}));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->requestedFile().isEmpty(), 10000);
        QTest::qWait(300);   // nothing else starts
        QCOMPARE(m_window->player()->requestedFile(), episodes.first());
        QCOMPARE(m_window->playlist()->current(), episodes.first());
    }

    void episodesDroppedAboveStillPlayFirst()
    {
        // A and B are in the list, stopped. Six episodes on a slow drive are
        // dropped above A, then a film from it is added at the end, then a
        // song from the local disk. The film's look answers first (fewer
        // files to look at) and goes in at the end, elsewhere than the
        // episodes. As on a local disk, the first episode plays: it was
        // opened first. (The film used to: the start held for the episodes
        // moved to it, and only files going to the same place held it.)
        lateAnswersElsewhere(true);
    }

    void aFilmDroppedAboveStillLetsTheFirstOpenedPlay()
    {
        // As above, but the episodes are added at the end and the film is
        // dropped above A: the film answers first, and still the first
        // episode plays, not the film.
        lateAnswersElsewhere(false);
    }

    void theFirstOpenedPlaysInWhateverOrderTheDriveAnswers_data()
    {
        QTest::addColumn<QString>("episodes");   // files, nothing (to play), folder, filmNamedFolder
        QTest::addColumn<bool>("episodesAbove");
        QTest::addColumn<QString>("film");       // file, nothing (to play)
        QTest::addColumn<bool>("filmAbove");
        QTest::addColumn<bool>("filmFirst");     // the drive answers for the film first
        QTest::addColumn<QString>("plays");      // episode, film, song

        const QString files = QStringLiteral("files");
        const QString nothing = QStringLiteral("nothing");
        const QString folder = QStringLiteral("folder");
        const QString film = QStringLiteral("file");
        const QString episode = QStringLiteral("episode");
        QTest::newRow("episodes above, film at the end answers first")
            << files << true << film << false << true << episode;
        QTest::newRow("episodes above, film at the end answers last")
            << files << true << film << false << false << episode;
        QTest::newRow("episodes at the end, film above answers first")
            << files << false << film << true << true << episode;
        QTest::newRow("both at the end, film answers first")
            << files << false << film << false << true << episode;
        QTest::newRow("both above, film answers first")
            << files << true << film << true << true << episode;
        QTest::newRow("a folder above being read, film at the end answers first")
            << folder << true << film << false << true << episode;
        QTest::newRow("a folder named like a film above, film at the end answers first")
            << QStringLiteral("filmNamedFolder") << true << film << false << true << episode;
        QTest::newRow("nothing to play in the episodes above, film answers first")
            << nothing << true << film << false << true << QStringLiteral("film");
        QTest::newRow("nothing to play in the episodes above, film answers last")
            << nothing << true << film << false << false << QStringLiteral("film");
        QTest::newRow("nothing to play in either, the song plays")
            << nothing << true << nothing << false << true << QStringLiteral("song");
    }

    void theFirstOpenedPlaysInWhateverOrderTheDriveAnswers()
    {
        // A and B are in the list, stopped. From a drive that hangs, the
        // episodes are opened, dropped above A or added at the end, then a
        // film, above A or at the end; then a song from the local disk is
        // added at the end. Nothing starts while the drive hangs. The drive
        // answers for one of them, then for the other, as the test chooses.
        // What plays is what plays on a local disk, where each open joins
        // the list at once: the first opened that has something to play,
        // wherever in the list it goes.
        REQUIRE_SLOW_DRIVE();
        QFETCH(QString, episodes);
        QFETCH(bool, episodesAbove);
        QFETCH(QString, film);
        QFETCH(bool, filmAbove);
        QFETCH(bool, filmFirst);
        QFETCH(QString, plays);
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        const QString song = kData + QStringLiteral("/tone.opus");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        // The episodes: three files; or their subtitles alone (nothing to
        // play); or a folder of them (read in the background); or a folder
        // named like a film ("Show.mkv", read once the drive tells it is a
        // folder).
        const bool noEpisodes = episodes == QLatin1String("nothing");
        const QString show = share.path()
                             + (episodes == QLatin1String("filmNamedFolder") ? QStringLiteral("/Show.mkv")
                                                                             : QStringLiteral("/Show"));
        QStringList episodeFiles;
        for (int i = 1; i <= 3; ++i) {
            const QString e = show + QStringLiteral("/Show S01E0%1.%2").arg(i).arg(noEpisodes ? "srt" : "mp4");
            QVERIFY(makeFile(e, noEpisodes ? QString() : kData + QStringLiteral("/clip_160x90.mp4")));
            episodeFiles << e;
        }
        const QStringList episodesOpened = episodes == QLatin1String("files") || noEpisodes ? episodeFiles
                                                                                            : QStringList({show});
        const QString films = share.path() + QStringLiteral("/Films");
        const bool noFilm = film == QLatin1String("nothing");
        const QString filmFile = films + (noFilm ? QStringLiteral("/Film.srt") : QStringLiteral("/Film.mp4"));
        QVERIFY(makeFile(filmFile, noFilm ? QString() : kData + QStringLiteral("/clip_30s.mp4")));
        const QString wanted = plays == QLatin1String("episode") ? episodeFiles.first()
                               : plays == QLatin1String("film")  ? filmFile
                                                                 : song;

        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        m_window->player()->stop();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isIdle(), 10000);
        QTest::qWait(200);
        const QString before = m_window->player()->requestedFile();
        slowdrive::Scope drive;
        slowdrive::hold(share.path(), kHeldLookMs * 5);
        const auto open = [this](const QStringList &paths, bool above) {
            if (above)
                emit m_window->playlistPanel()->pathsDropped(paths, 0);
            else
                m_window->addFiles(paths);
            QCoreApplication::processEvents();
        };
        open(episodesOpened, episodesAbove);
        open({filmFile}, filmAbove);
        m_window->addFiles({song});
        QVERIFY(m_window->isReadingFolders());
        QCOMPARE(m_window->player()->requestedFile(), before);   // the song waits for what was opened before

        // The drive answers for one; its files join the list (or it is said
        // that nothing in it plays).
        const auto answer = [&](bool forFilm) {
            m_window->controls()->showMessage(QString());
            slowdrive::letGo(forFilm ? films : show);
            const QString joins = forFilm ? (noFilm ? QString() : filmFile) : (noEpisodes ? QString() : episodeFiles.first());
            if (joins.isEmpty())
                QTRY_COMPARE_WITH_TIMEOUT(shownMessage(), QStringLiteral("Nothing to play: no video or audio files"),
                                          10000);
            else
                QTRY_VERIFY_WITH_TIMEOUT(m_window->playlist()->files().contains(joins), 10000);
        };
        answer(filmFirst);
        if (QTest::currentTestFailed())
            return;
        // Only the episodes, opened first, may start before the drive has
        // answered for both: anything else waits for them. (A start would
        // come with the answer, in the same turn of the event loop.)
        if (plays != QLatin1String("episode") || filmFirst) {
            QTest::qWait(50);
            QCOMPARE(m_window->player()->requestedFile(), before);
        }
        answer(!filmFirst);
        if (QTest::currentTestFailed())
            return;
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        slowdrive::reset();
        qInfo("list: %s", qPrintable(m_window->playlist()->files().join(QLatin1String(" | "))));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->requestedFile() != before, 10000);
        QTest::qWait(300);   // nothing else starts
        QCOMPARE(m_window->player()->requestedFile(), wanted);
        QCOMPARE(m_window->playlist()->current(), wanted);
    }

    void aHeldFilmTakenOutOfTheListLetsTheNextOpenedPlay()
    {
        // A is in the list, stopped. From a drive that hangs, the subtitles
        // of a show are added (nothing to play in them, but only the drive
        // can tell), then a film; then a song from the local disk. The
        // drive answers for the film first: it joins the list and waits
        // for the subtitles, opened first. It is taken out of the list
        // meanwhile. Once the drive says the subtitles have nothing to
        // play, the song plays: the next opened, as when the film is taken
        // out while it plays.
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString song = kData + QStringLiteral("/tone.opus");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        QStringList subtitles;
        for (int i = 1; i <= 3; ++i) {
            const QString s = share.path() + QStringLiteral("/Show/Show S01E0%1.srt").arg(i);
            QVERIFY(makeFile(s));
            subtitles << s;
        }
        const QString film = share.path() + QStringLiteral("/Films/Film.mp4");
        QVERIFY(makeFile(film, kData + QStringLiteral("/clip_30s.mp4")));
        m_window->openFiles({a});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        m_window->player()->stop();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isIdle(), 10000);
        QTest::qWait(200);
        slowdrive::Scope drive;
        slowdrive::hold(share.path(), kHeldLookMs * 5);
        m_window->addFiles(subtitles);
        m_window->addFiles({film});
        m_window->addFiles({song});
        QCOMPARE(m_window->playlist()->files(), QStringList({a, song}));
        slowdrive::letGo(share.path() + QStringLiteral("/Films"));
        QTRY_COMPARE_WITH_TIMEOUT(m_window->playlist()->files(), QStringList({a, film, song}), 10000);
        QTest::qWait(200);
        QCOMPARE(m_window->player()->requestedFile(), a);   // the subtitles were opened first
        m_window->playlist()->remove({1});
        QCOMPARE(m_window->playlist()->files(), QStringList({a, song}));
        m_window->controls()->showMessage(QString());
        slowdrive::letGo(share.path() + QStringLiteral("/Show"));
        QTRY_COMPARE_WITH_TIMEOUT(shownMessage(), QStringLiteral("Nothing to play: no video or audio files"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        slowdrive::reset();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->requestedFile(), song, 10000);
        QCOMPARE(m_window->playlist()->current(), song);
    }

    void nothingWaitingStartsAfterThePersonsOwnStop_data()
    {
        QTest::addColumn<QString>("way");   // how the person starts something
        QTest::newRow("a row picked") << QStringLiteral("row");
        QTest::newRow("Next pressed") << QStringLiteral("next");
        QTest::newRow("Play pressed") << QStringLiteral("play");
        QTest::newRow("Previous pressed") << QStringLiteral("previous");
        QTest::newRow("Open Files") << QStringLiteral("open");
        QTest::newRow("folder opened") << QStringLiteral("folder");
    }

    void nothingWaitingStartsAfterThePersonsOwnStop()
    {
        // A and B are in the list, stopped. From a drive that hangs, the
        // subtitles of a show are added, then a song from the local disk:
        // the song waits for the subtitles, opened first. Meanwhile the
        // person starts something (picks B's row, presses Next, Play or
        // Previous, or opens a file or a folder of the local disk) and
        // stops it. Once the drive says the subtitles have nothing to play,
        // nothing starts: the song stopped waiting when the person's own
        // choice played.
        REQUIRE_SLOW_DRIVE();
        QFETCH(QString, way);
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        const QString song = kData + QStringLiteral("/tone.opus");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        QTemporaryDir local;
        QVERIFY(local.isValid());
        const QString subtitles = share.path() + QStringLiteral("/Show/Show S01E01.srt");
        QVERIFY(makeFile(subtitles));
        const QString c = local.path() + QStringLiteral("/c.mp4");
        QVERIFY(makeFile(c, b));
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        const bool previous = way == QLatin1String("previous");
        if (previous) {   // B plays, so Previous has A to go back to
            m_window->playRow(1);
            QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), b, 10000);
        }
        m_window->player()->stop();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isIdle(), 10000);
        slowdrive::Scope drive;
        slowdrive::hold(share.path(), kHeldLookMs * 5);
        m_window->addFiles({subtitles});
        m_window->addFiles({song});
        QCOMPARE(m_window->playlist()->files(), QStringList({a, b, song}));
        QCOMPARE(m_window->player()->requestedFile(), previous ? b : a);   // the song waits
        QString expected = b;
        if (way == QLatin1String("row")) {
            m_window->playRow(1);
        } else if (way == QLatin1String("next")) {
            m_window->playNext();
        } else if (way == QLatin1String("play")) {
            m_window->togglePlayPause();
            expected = a;
        } else if (previous) {
            m_window->playPrevious();
            expected = a;
        } else if (way == QLatin1String("open")) {
            m_window->openFiles({c});
            expected = c;
        } else {
            m_window->openFiles({local.path()});
            expected = c;
        }
        // Until the window has read that the file loaded: currentFile()
        // alone keeps the stopped file's name, so after Play (A again) it
        // would be true at once, and the Stop below could come before
        // Play's load is under way.
        QVERIFY(untilLoaded(*m_window->player(), expected));
        m_window->player()->stop();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isIdle(), 10000);
        slowdrive::letGo();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        slowdrive::reset();
        QTest::qWait(200);
        QCOMPARE(m_window->player()->requestedFile(), expected);
        QVERIFY(m_window->player()->isIdle());
    }

    void undoAfterTheSlowDriveAnsweredWhileClearedBringsTheFilmBack()
    {
        // As above, but the drive answers between the Clear and the Undo:
        // its answer went to nobody, so the film is looked at again (read in
        // the background) and joins after A.
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString film = share.path() + QStringLiteral("/Film.mp4");
        QVERIFY(makeFile(film, kData + QStringLiteral("/clip_160x90.mp4")));
        m_window->openFiles({a});
        QVERIFY(untilLoaded(*m_window->player(), a));
        slowdrive::Scope drive;
        slowdrive::hold(share.path(), kHeldLookMs);
        m_window->addFiles({film});
        QVERIFY(slowdrive::waitUntilHeld());
        m_window->clearPlaylist();
        QCOMPARE(m_window->playlist()->count(), 0);
        QVERIFY(!m_window->isReadingFolders());
        slowdrive::letGo();
        QVERIFY(FolderScan::waitForAllThreads(10000));
        QCoreApplication::processEvents();   // the late answer, for nobody
        QCOMPARE(m_window->playlist()->count(), 0);
        QSignalSpy loaded(m_window->player(), &MpvPlayer::fileLoaded);
        m_window->undoClear();
        QVERIFY(loadedFirst(loaded, a));
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, film}));
        QCOMPARE(m_window->playlist()->current(), a);
    }

    void playingGoesOnWhenTheListRanOutWhileASlowDriveIsAsked()
    {
        // A (1 s) plays to its end while the look at a film on a drive that
        // hangs is still out: once the drive answers, the film plays, as
        // the next file found of a folder being read would.
        REQUIRE_SLOW_DRIVE();
        m_window->player()->setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("no"));
        QTemporaryDir local;
        QVERIFY(local.isValid());
        const QString a = local.path() + QStringLiteral("/a.mp4");
        QVERIFY(makeFile(a, kData + QStringLiteral("/h264_640x360.mp4")));   // 1 s
        QTemporaryDir share;
        QVERIFY(share.isValid());
        const QString film = share.path() + QStringLiteral("/Film.mp4");
        QVERIFY(makeFile(film, kData + QStringLiteral("/clip_30s.mp4")));
        QSignalSpy ended(m_window->player(), &MpvPlayer::reachedEnd);
        m_window->openFiles({a});
        QVERIFY(untilLoaded(*m_window->player(), a));
        slowdrive::Scope drive;
        slowdrive::hold(share.path(), kHeldLookMs * 5);
        m_window->addFiles({film});
        QVERIFY(slowdrive::waitUntilHeld());
        QTRY_VERIFY_WITH_TIMEOUT(ended.count() > 0, 10000);
        QVERIFY(m_window->isReadingFolders());
        slowdrive::letGo();
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), film, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->player()->isIdle(), 10000);
        QCOMPARE(m_window->playlist()->files(), QStringList({a, film}));
        QVERIFY(!m_window->isReadingFolders());
    }

    void nothingToPlaySaysWhichFolder()
    {
        // One folder with nothing to play in it is named; anything else
        // gets the general line (the folder is told apart on the reading
        // thread now, not by the window: FolderScan::askedOneFolder()).
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString empty = dir.path() + QStringLiteral("/Empty Shelf");
        QVERIFY(QDir().mkpath(empty));
        QVERIFY(makeFile(empty + QStringLiteral("/notes.txt"), kData + QStringLiteral("/not_media.txt")));
        m_window->addFiles({empty});
        QTRY_COMPARE_WITH_TIMEOUT(shownMessage(), QStringLiteral("No video or audio files in Empty Shelf"), 10000);
        m_window->controls()->showMessage(QString());
        m_window->addFiles({empty, empty + QStringLiteral("/notes.txt")});
        QTRY_COMPARE_WITH_TIMEOUT(shownMessage(), QStringLiteral("Nothing to play: no video or audio files"), 10000);
        QCOMPARE(m_window->playlist()->count(), 0);
    }

    void aFolderThatMayNotBeReadIsntCalledEmpty()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString locked = dir.path() + QStringLiteral("/Locked Shelf");
        QVERIFY(QDir().mkpath(locked));
        QVERIFY(makeFile(locked + QStringLiteral("/Film.mp4"), kData + QStringLiteral("/h264_640x360.mp4")));
        const LockedFolder lock(locked);
        QVERIFY(lock.isSet());
        if (!QDir(locked).isEmpty())
            VP_SKIP("Permissions don't lock a folder for this user (the system's administrator)");
        m_window->addFiles({locked});
        QTRY_COMPARE_WITH_TIMEOUT(shownMessage(),
                                  QStringLiteral("Can't open Locked Shelf: there is no permission to read the folder"),
                                  10000);
        QCOMPARE(m_window->playlist()->count(), 0);
    }

private:
    /// The message the bar has to say, whole (it may show it shortened).
    QString shownMessage() const { return m_window->controls()->message(); }

    /// A and B are in the list, stopped. Six episodes on a slow drive
    /// (each look kOutOfOrderLookMs) and a film from it are opened, one
    /// dropped above A and the other added at the end: the episodes above
    /// (`episodesAbove`), or the film. Then a song from the local disk is
    /// added at the end. The film's look asks the drive fewer times, so it
    /// answers first. The episodes were opened first: the first episode
    /// plays, as on a local disk.
    void lateAnswersElsewhere(bool episodesAbove)
    {
        REQUIRE_SLOW_DRIVE();
        const QString a = kData + QStringLiteral("/clip_30s.mp4");
        const QString b = kData + QStringLiteral("/clip_160x90.mp4");
        const QString song = kData + QStringLiteral("/tone.opus");
        QTemporaryDir share;
        QVERIFY(share.isValid());
        QStringList episodes;
        for (int i = 1; i <= 6; ++i) {
            const QString episode = share.path() + QStringLiteral("/Show/Show S01E0%1.mp4").arg(i);
            QVERIFY(makeFile(episode, kData + QStringLiteral("/clip_160x90.mp4")));
            episodes << episode;
        }
        const QString film = share.path() + QStringLiteral("/Films/Film.mp4");
        QVERIFY(makeFile(film, kData + QStringLiteral("/clip_30s.mp4")));
        m_window->openFiles({a, b});
        QTRY_COMPARE_WITH_TIMEOUT(m_window->player()->currentFile(), a, 10000);
        m_window->player()->stop();
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->isIdle(), 10000);
        QTest::qWait(200);
        const QString before = m_window->player()->requestedFile();
        slowdrive::Scope drive;
        slowdrive::slowDown(share.path(), kOutOfOrderLookMs);
        if (episodesAbove) {
            emit m_window->playlistPanel()->pathsDropped(episodes, 0);
            QCoreApplication::processEvents();
            m_window->addFiles({film});
        } else {
            m_window->addFiles(episodes);
            emit m_window->playlistPanel()->pathsDropped({film}, 0);
            QCoreApplication::processEvents();
        }
        m_window->addFiles({song});
        QVERIFY(m_window->isReadingFolders());
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isReadingFolders(), 30000);
        slowdrive::reset();
        const QStringList list = m_window->playlist()->files();
        QCOMPARE(list, episodesAbove ? episodes + QStringList({a, b, film, song})
                                     : QStringList({film, a, b}) + episodes + QStringList({song}));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->requestedFile() != before, 10000);
        QTest::qWait(300);   // nothing else starts
        QCOMPARE(m_window->player()->requestedFile(), episodes.first());
        QCOMPARE(m_window->playlist()->current(), episodes.first());
    }

    Times measure(const std::function<void()> &act) { return measure(act, m_tree.expected); }

    /// `beforeHandOver`, if any, runs on the reading thread just before it
    /// hands over the first file (a test's plant: more work for it).
    Times measure(const std::function<void()> &act, const QStringList &expected,
                  const std::function<void()> &beforeHandOver = {})
    {
        Times t;
        Playlist *list = m_window->playlist();
        MpvPlayer *player = m_window->player();
        StallMeter stall;
        stall.leaveOutComposing(m_window->findChild<MpvVideoWidget *>());
        QElapsedTimer clock;
        bool loaded = false;
        auto conn = connect(player, &MpvPlayer::fileLoaded, this, [&] {
            if (player->currentFile() == expected.first() && t.playing < 0)
                t.playing = clock.elapsed();
            loaded = true;
        });
        const auto look = [&] {
            const int n = list->count();
            if (n > 0 && t.firstRow < 0)
                t.firstRow = clock.elapsed();
            if (n >= int(expected.size()) && t.allRows < 0)
                t.allRows = clock.elapsed();
        };
        auto rows = connect(list, &Playlist::rowsInserted, this, look);
        auto reset = connect(list, &Playlist::modelReset, this, look);
        // The reading thread's waits for a CPU until it hands over the
        // first file, read on that thread (check()): a thread of its own,
        // started for this reading, so all of its waits are since act().
        // Never the window's thread, whose waits since the test began are
        // no part of this. And the CPU time the app's other threads used
        // from act() until then: the whole process's, less the reading
        // thread's own.
        std::atomic<bool> handedOver{false};
        std::atomic<qint64> readerWaitNs{-1};
        std::atomic<qint64> othersCpuNs{-1};
        std::atomic<qint64> processCpuAtAct{-1};
        QThread *const windowThread = thread();
        media::setHandOverHookForTests([&handedOver, &readerWaitNs, &othersCpuNs, &processCpuAtAct, windowThread,
                                        &beforeHandOver, first = expected.first()](const QStringList &files) {
            if (handedOver.load() || QThread::currentThread() == windowThread || !files.contains(first))
                return;
            if (beforeHandOver)
                beforeHandOver();
            qint64 readerCpuNs = -1;
            const qint64 waited = StallMeter::threadWaitsForACpuNs(&readerCpuNs);
            const qint64 processCpuNs = StallMeter::processCpuNs();
            if (waited >= 0 && readerCpuNs >= 0 && processCpuNs >= 0 && processCpuAtAct.load() >= 0)
                othersCpuNs.store(std::max<qint64>(0, processCpuNs - processCpuAtAct.load() - readerCpuNs));
            readerWaitNs.store(waited);
            handedOver.store(true);
        });
        const auto unhook = qScopeGuard([] { media::setHandOverHookForTests({}); });

        stall.start();
        clock.start();
        processCpuAtAct.store(StallMeter::processCpuNs());
        act();
        t.call = clock.elapsed();
        stall.tick();
        QElapsedTimer limit;
        limit.start();
        while ((t.allRows < 0 || t.playing < 0) && limit.elapsed() < 60000)
            QTest::qWait(5);
        look();
        // Keep watching a little past the end of the reading: a freeze the
        // end of a reading leaves behind (work it queues, or the first file
        // settling) is as bad for the viewer as one during it. Then one last
        // reading, so a freeze still going on now counts too.
        while (m_window->isReadingFolders() && limit.elapsed() < 60000)
            QTest::qWait(5);
        QTest::qWait(500);
        stall.tick();
        stall.stop();
        t.longestStall = stall.longest();
        t.longestStallWork = stall.longestOwnWork();
        t.longestStallWall = stall.longestWall();
        t.longestStallComposing = stall.longestComposing();
        t.longestStallBlocked = stall.longestBlockedSaid();
        t.composingShared = stall.composingShared();
        // Waits the app's other threads may have caused are the app's: only
        // those beyond their CPU time are left out (firstFileOwn()).
        if (readerWaitNs.load() >= 0 && othersCpuNs.load() >= 0) {
            t.readerCpuWait = readerWaitNs.load() / 1000000;
            t.appCpuMeanwhile = othersCpuNs.load() / 1000000;
            t.readerWaitLeftOut = std::max<qint64>(0, t.readerCpuWait - t.appCpuMeanwhile);
        }
        disconnect(conn);
        disconnect(rows);
        disconnect(reset);
        return t;
    }

    /// The first file's time as the owner's bar counts it: less the reading
    /// thread's waits for a CPU until it handed that file over, but only
    /// those beyond the CPU time the app's other threads used meanwhile
    /// (see check()).
    static qint64 firstFileOwn(const Times &t) { return t.playing - t.readerWaitLeftOut; }

    static QString firstFileSaid(const Times &t)
    {
        return QStringLiteral("%1 ms (%2 ms with %3 ms of the reading thread's waits for a CPU: it waited %4 ms "
                              "while the app's other threads ran %5 ms)")
            .arg(firstFileOwn(t)).arg(t.playing).arg(t.readerWaitLeftOut).arg(t.readerCpuWait).arg(t.appCpuMeanwhile);
    }

    /// What the window was blocked on in its longest stall, for a report.
    static QString blockedSaid(const Times &t)
    {
        return t.longestStallBlocked.isEmpty() ? QString() : QStringLiteral("; blocked: ") + t.longestStallBlocked;
    }

    void check(const Times &t, const QString &how) { check(t, how, m_tree.expected); }

    void check(const Times &t, const QString &how, const QStringList &expected)
    {
        report(QStringLiteral("%1: call returned %2 ms, first row %3 ms, all %4 rows %5 ms, first file plays %6, "
                              "longest the window stopped answering %7 ms (its own work %8 ms; %9 ms with waits for "
                              "a CPU, and %10 ms of software OpenGL composing left out%11)")
                   .arg(how).arg(t.call).arg(t.firstRow).arg(expected.size()).arg(t.allRows)
                   .arg(firstFileSaid(t)).arg(t.longestStall).arg(t.longestStallWork).arg(t.longestStallWall)
                   .arg(t.longestStallComposing).arg(blockedSaid(t)));
        // The whole list, in natural order, and the first file plays.
        QCOMPARE(m_window->playlist()->files(), expected);
        QVERIFY2(t.playing >= 0, "the first file never played");
        QCOMPARE(m_window->playlist()->currentIndex(), 0);

        // The owner's bar (kFirstFileMs, kStallMs). Here the first file
        // plays after about 0.05 s and the window stops for 0.08 s at most,
        // also beside full CPU load (most of it in the half second after the
        // reading ends), so a miss is a real slowdown,
        // not a slow machine (VP_BIG_FOLDER_REPORT=1 prints the times). A
        // folder of 25,000 files takes longer: all of its names are read and
        // sorted before the first can play. About 0.16 s here, 0.3-0.4 s
        // beside the whole test suite and a CPU hog on 4 cores, under 1 s
        // beside a heavier hog (it was 0.8-1.3 s, and over 2 s, before the
        // names sorted by naturalSortKey(); tst_playlist holds that work to
        // a budget of the reading thread's own time). The waits for a CPU are
        // left out of the stall (StallMeter): they are the machine's, not
        // the app's. So are the reading thread's, until it hands the first
        // file over, from the first file's time. On GitHub's runners,
        // beside the rest of the suite, 25,000 files took 0.5-2.1 s to their
        // first file (0.9 s in the middle of 76 runs), and beside the suite
        // on 2 cores here up to 1.8 s: of that the reading thread waited
        // for a CPU 0.6-1.3 s, while its own work stayed at 0.1 s, as on an
        // idle machine, and the app's other threads ran under 0.03 s. But
        // waits the app's own threads cause are the app's: a player that
        // kept the CPUs busy while a folder is read keeps the person
        // waiting. So only the waits beyond the CPU time the app's other
        // threads used meanwhile are left out, on any CPU, which may count
        // some of the machine's waits too, never fewer of the app's
        // (theAppsOwnThreadsStarvingTheReaderCount()). Everything else still
        // counts in full: the reading thread's work, any wait of its for
        // the disk or a lock, and the window and mpv from the hand-over on.
        QVERIFY2(t.composingShared.isEmpty(), qPrintable(t.composingShared));
        QVERIFY2(t.call < kStallMs, qPrintable(QStringLiteral("the %1 call itself took %2 ms").arg(how).arg(t.call)));
        QVERIFY2(firstFileOwn(t) < kFirstFileMs,
                 qPrintable(QStringLiteral("the first file took %1 to start (%2)").arg(firstFileSaid(t)).arg(how)));
        QVERIFY2(t.longestStall < kStallMs,
                 qPrintable(QStringLiteral("the window stopped answering for %1 ms (its own work %2 ms; %3 ms with "
                                           "waits for a CPU and %4 ms of software OpenGL composing, both left out) "
                                           "while the folder was read or just after (%5)%6")
                                .arg(t.longestStall).arg(t.longestStallWork).arg(t.longestStallWall)
                                .arg(t.longestStallComposing).arg(how).arg(blockedSaid(t))));
        QVERIFY2(t.allRows < 10000, "the list took more than 10 s");
    }

    /// A drop from a file manager over the playing video, at `x` of its
    /// width: the left half is "Play now", the right "Add to playlist".
    void dropAt(const QStringList &paths, double x)
    {
        QMimeData mime;
        QList<QUrl> urls;
        for (const QString &p : paths)
            urls.append(QUrl::fromLocalFile(p));
        mime.setUrls(urls);
        const QPoint pos(int(m_window->width() * x), m_window->height() / 2);
        QDragEnterEvent enter(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(m_window.get(), &enter);
        QVERIFY(enter.isAccepted());
        QDropEvent drop(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(m_window.get(), &drop);
        QVERIFY(drop.isAccepted());
    }

    /// The bars of a window while a network drive is slow (kNetworkStallMs,
    /// kNetworkBusyMs), after stall.stop().
    static void checkNetworkStall(const StallMeter &stall)
    {
        const QString blocked = stall.longestBlockedSaid().isEmpty()
                                    ? QString()
                                    : QStringLiteral("; blocked: ") + stall.longestBlockedSaid();
        report(QStringLiteral("slow drive: the longest single wait %1 ms, the window stopped answering for %2 ms "
                              "(its own work %3 ms; %4 ms with waits for a CPU, and %5 ms of the software OpenGL "
                              "composing the window left out%6)")
                   .arg(stall.longestWait()).arg(stall.longest()).arg(stall.longestOwnWork())
                   .arg(stall.longestWall()).arg(stall.longestComposing()).arg(blocked));
        QVERIFY2(stall.composingShared().isEmpty(), qPrintable(stall.composingShared()));
#ifdef Q_OS_LINUX
        QVERIFY2(stall.longestWait() >= 0, "the window's thread could not be watched");
#endif
        QVERIFY2(stall.longestWait() < kNetworkStallMs,
                 qPrintable(QStringLiteral("the window waited %1 ms at a stretch (for the drive, or for "
                                           "something else)").arg(stall.longestWait())));
        QVERIFY2(stall.longest() < kNetworkBusyMs,
                 qPrintable(QStringLiteral("the window stopped answering for %1 ms (its own work %2 ms, blocked the "
                                           "rest; %3 ms with waits for a CPU and %4 ms of software OpenGL "
                                           "composing, both left out%5)")
                                .arg(stall.longest()).arg(stall.longestOwnWork()).arg(stall.longestWall())
                                .arg(stall.longestComposing()).arg(blocked)));
    }

    static void report(const QString &line)
    {
        if (qEnvironmentVariableIsSet("VP_BIG_FOLDER_REPORT"))
            qInfo("%s", qPrintable(line));
    }

    QTemporaryDir m_dir;
    bigfolder::Tree m_tree;
    std::unique_ptr<MainWindow> m_window;
};

QTEST_MAIN(TestBigFolder)
#include "tst_big_folder.moc"
