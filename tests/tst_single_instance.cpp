// One window for all opens (src/instance/SingleInstance): a later start
// hands its files to the running one, a crash leaves nothing that blocks the
// next start, and starts that race each other end up with one window.
// Headless: no display or media needed.

#include "instance/SingleInstance.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLocalServer>
#include <QLockFile>
#include <QProcess>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTest>
#include <QUuid>

#include <algorithm>
#include <atomic>
#include <future>
#include <vector>

#ifdef Q_OS_UNIX
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

using Role = SingleInstance::Role;

class TestSingleInstance : public QObject
{
    Q_OBJECT

    // A key of its own for each test: never the user's real player.
    QString freshKey() const
    {
        return QStringLiteral("vp-test-") + QUuid::createUuid().toString(QUuid::Id128).left(12);
    }

    // Starts another instance on a thread of its own (start() blocks while
    // the primary, on this thread, has to answer) and waits for its role.
    static Role startOther(const QString &key, const QStringList &files, int timeoutMs = 5000)
    {
        auto result = std::async(std::launch::async, [key, files, timeoutMs] {
            SingleInstance other(key);
            return other.start(files, timeoutMs);
        });
        // Keep this thread's event loop going so the primary can answer.
        QElapsedTimer timer;
        timer.start();
        while (result.wait_for(std::chrono::seconds(0)) != std::future_status::ready
               && timer.elapsed() < timeoutMs + 10000)
            QTest::qWait(5);
        return result.get();
    }

private slots:
    void messageRoundTrip()
    {
        const QStringList files{QStringLiteral("/a b/ünï.mkv"), QStringLiteral("C:\\x\\\"q\".mp4"),
                                QStringLiteral("http://example.invalid/v.webm")};
        bool complete = false;
        const QByteArray wire = SingleInstance::encode(files);
        QCOMPARE(SingleInstance::decode(wire.left(wire.size() - 1), &complete), std::nullopt);
        QVERIFY(!complete);
        QCOMPARE(SingleInstance::decode(wire, &complete), files);
        QVERIFY(complete);
        QCOMPARE(SingleInstance::decode(SingleInstance::encode({}), &complete), QStringList{});
        QCOMPARE(SingleInstance::decode("VP9\n[]\n", &complete), std::nullopt);
        QVERIFY(complete);
        QCOMPARE(SingleInstance::decode("VP1\n{\"a\":1}\n", &complete), std::nullopt);
        QCOMPARE(SingleInstance::decode("VP1\n[1]\n", &complete), std::nullopt);
    }

    // The first start owns the window; a second one hands over its files,
    // in its order, and is told to exit.
    void secondStartHandsOverFiles()
    {
        const QString key = freshKey();
        SingleInstance first(key);
        QCOMPARE(first.start({QStringLiteral("/first.mp4")}), Role::Primary);
        QSignalSpy received(&first, &SingleInstance::filesReceived);

        const QStringList files{QStringLiteral("/videos/b.mkv"), QStringLiteral("/videos/a.mkv"),
                                QStringLiteral("/music/c.flac")};
        QCOMPARE(startOther(key, files), Role::Sent);
        QTRY_COMPARE(received.size(), 1);
        QCOMPARE(received.at(0).at(0).toStringList(), files);

        // A start with no files only brings the window to the front.
        QCOMPARE(startOther(key, {}), Role::Sent);
        QTRY_COMPARE(received.size(), 2);
        QCOMPARE(received.at(1).at(0).toStringList(), QStringList{});
    }

    // Once the first one has quit, the next start owns the window.
    void nextStartAfterQuitIsPrimary()
    {
        const QString key = freshKey();
        {
            SingleInstance first(key);
            QCOMPARE(first.start({}), Role::Primary);
        }
        QVERIFY(!QFile::exists(SingleInstance(key).lockFilePath()));
        SingleInstance next(key);
        QCOMPARE(next.start({}), Role::Primary);
    }

    // A crash leaves the lock file behind, naming a process that is gone:
    // the next start takes it over.
    void staleLockAfterCrash()
    {
        const QString key = freshKey();
        const QString lockPath = SingleInstance(key).lockFilePath();
        // The PID of a process that has ended (QLockFile's format: PID,
        // program name, host name).
        QProcess gone;
#ifdef Q_OS_WIN
        gone.start(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("exit")});
#else
        gone.start(QStringLiteral("true"), {});
#endif
        QVERIFY(gone.waitForStarted());
        const qint64 pid = gone.processId();
        QVERIFY(gone.waitForFinished());
        QFile lock(lockPath);
        QVERIFY(lock.open(QIODevice::WriteOnly));
        lock.write(QByteArray::number(pid) + "\nVideoPlayer\n" + QSysInfo::machineHostName().toUtf8() + "\n");
        lock.close();

        SingleInstance next(key);
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(next.start({}), Role::Primary);
        QVERIFY2(timer.elapsed() < 3000, "a stale lock must not hold up the start");
        QCOMPARE(startOther(key, {QStringLiteral("/x.mp4")}), Role::Sent);
    }

#ifdef Q_OS_UNIX
    // A crash on Linux or macOS also leaves the socket file behind, which
    // nobody listens on any more: it must not stop the next start from
    // listening, nor make a later start think the app runs.
    void staleSocketAfterCrash()
    {
        const QString key = freshKey();
        const QString socketPath = QDir(QDir::tempPath()).filePath(key);
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        QVERIFY(fd >= 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const QByteArray native = QFile::encodeName(socketPath);
        QVERIFY(size_t(native.size()) < sizeof(addr.sun_path));
        memcpy(addr.sun_path, native.constData(), native.size());
        QCOMPARE(::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)), 0);
        ::close(fd);   // the file stays, as after a crash
        QVERIFY(QFile::exists(socketPath));

        SingleInstance next(key);
        QCOMPARE(next.start({}), Role::Primary);
        QSignalSpy received(&next, &SingleInstance::filesReceived);
        QCOMPARE(startOther(key, {QStringLiteral("/y.mp4")}), Role::Sent);
        QTRY_COMPARE(received.size(), 1);
    }
#endif

    // Explorer starts the app once per selected file, all at about the same
    // moment: one of them owns the window and every other file reaches it.
    void racingStartsEndUpInOneWindow()
    {
        const QString key = freshKey();
        constexpr int kStarts = 6;
        std::vector<std::future<Role>> starts;
        std::vector<std::unique_ptr<SingleInstance>> primaries(kStarts);
        std::atomic<int> received{0};
        // Each start runs on a thread of its own. The one that becomes
        // primary counts what reaches it and moves to this thread, whose
        // event loop (the waits below) answers the others.
        for (int i = 0; i < kStarts; ++i) {
            starts.push_back(std::async(std::launch::async, [&, i] {
                auto instance = std::make_unique<SingleInstance>(key);
                connect(instance.get(), &SingleInstance::filesReceived, [&received] { ++received; });
                const Role role = instance->start({QStringLiteral("/clip%1.mp4").arg(i)}, 10000);
                if (role == Role::Primary) {
                    instance->moveToThread(QCoreApplication::instance()->thread());
                    primaries[i] = std::move(instance);
                }
                return role;
            }));
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            std::all_of(starts.begin(), starts.end(),
                        [](auto &f) { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }),
            30000);
        int primaryCount = 0, sent = 0;
        for (auto &f : starts) {
            const Role role = f.get();
            primaryCount += role == Role::Primary;
            sent += role == Role::Sent;
        }
        QCOMPARE(primaryCount, 1);
        QCOMPARE(sent, kStarts - 1);
        QTRY_COMPARE(received.load(), kStarts - 1);
    }

    // A primary that holds the lock but never answers (hung) must not keep
    // a later start from opening at all.
    void hungPrimaryDoesNotBlockStart()
    {
        const QString key = freshKey();
        QLockFile held(SingleInstance(key).lockFilePath());
        QVERIFY(held.tryLock(0));
        QElapsedTimer timer;
        timer.start();
        SingleInstance next(key);
        QCOMPARE(next.start({QStringLiteral("/z.mp4")}, 800), Role::Standalone);
        QVERIFY(timer.elapsed() < 5000);
        QVERIFY(!next.errorString().isEmpty());
    }

    // Two user accounts never share a window (nor see each other's files),
    // also where the environment names no user.
    void keyIsPerUser()
    {
        const QString key = SingleInstance::defaultKey();
        QVERIFY(key.startsWith(QStringLiteral("VideoPlayer-")));
        QCOMPARE(key, SingleInstance::defaultKey());
        const QByteArray user = qgetenv("USER"), userName = qgetenv("USERNAME");
        qputenv("USER", "someone-else");
        qputenv("USERNAME", "someone-else");
        const QString other = SingleInstance::defaultKey();
        qputenv("USER", user);
        qputenv("USERNAME", userName);
        QVERIFY(other != key);
#ifdef Q_OS_UNIX
        // No user name at all: the user id and home folder still tell
        // accounts apart, so the key is not one shared by everybody.
        qunsetenv("USER");
        qunsetenv("USERNAME");
        const QString nameless = SingleInstance::defaultKey();
        qputenv("USER", user);
        qputenv("USERNAME", userName);
        const QByteArray emptyHash = QCryptographicHash::hash(QByteArray(), QCryptographicHash::Sha256).toHex();
        QVERIFY(nameless != QStringLiteral("VideoPlayer-") + QString::fromLatin1(emptyHash.left(16)));
#endif
    }
};

QTEST_GUILESS_MAIN(TestSingleInstance)
#include "tst_single_instance.moc"
