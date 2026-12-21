// One window for all opens (src/instance/SingleInstance): a later start
// hands its files to the running one, a crash leaves nothing that blocks the
// next start, and starts that race each other end up with one window.
// Headless: no display or media needed.

#include "ProcessWait.h"
#include "instance/SingleInstance.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSignalSpy>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QTest>
#include <QUuid>

#include <algorithm>
#include <future>
#include <vector>

#ifdef Q_OS_UNIX
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

using Role = SingleInstance::Role;

// A stand-in for a running player that answers a start as soon as it
// connects, and takes in what the start sent only `holdMs` later. Until then
// it reads at most a few bytes, set before it takes up the connection: on
// Windows, where a local socket is a pipe with no buffer of its own, the
// start's write stays unfinished for that long, so the answer comes first.
class AnswersFirst : public QLocalServer
{
public:
    explicit AnswersFirst(int holdMs)
        : m_holdMs(holdMs)
    {
    }
    QByteArray got;   // what the start sent, its confirmation too

protected:
    void incomingConnection(quintptr descriptor) override
    {
        auto *socket = new QLocalSocket(this);
        socket->setReadBufferSize(4);
        socket->setSocketDescriptor(descriptor);
        socket->write("OK\n");
        socket->flush();
        QTimer::singleShot(m_holdMs, socket, [this, socket] {
            socket->setReadBufferSize(0);
            connect(socket, &QLocalSocket::readyRead, socket, [this, socket] { take(socket); });
            take(socket);
        });
    }

private:
    void take(QLocalSocket *socket)
    {
        got += socket->readAll();
        if (got.endsWith("ACK\n"))
            socket->disconnectFromServer();
    }

    int m_holdMs;
};

class TestSingleInstance : public QObject
{
    Q_OBJECT

    // A key of its own for each test: never the user's real player.
    QString freshKey() const
    {
        return QStringLiteral("vp-test-") + QUuid::createUuid().toString(QUuid::Id128).left(12);
    }

    // A copy of this program in one of the modes of childMain() below.
    static std::unique_ptr<QProcess> child(const QString &mode, const QString &key, int expect = 0)
    {
        auto p = std::make_unique<QProcess>();
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("VP_TEST_CHILD"), mode);
        env.insert(QStringLiteral("VP_TEST_KEY"), key);
        env.insert(QStringLiteral("VP_TEST_EXPECT"), QString::number(expect));
        p->setProcessEnvironment(env);
        p->start(QCoreApplication::applicationFilePath(), {});
        return p;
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
        // This version's starts confirm; an older version's ("VP1") don't.
        bool confirms = false;
        QVERIFY(wire.startsWith("VP2\n"));
        QCOMPARE(SingleInstance::decode(wire, &complete, &confirms), files);
        QVERIFY(confirms);
        QCOMPARE(SingleInstance::decode("VP1\n[\"/o.mp4\"]\n", &complete, &confirms),
                 QStringList{QStringLiteral("/o.mp4")});
        QVERIFY(!confirms);
    }

    // The files of a start count only once it confirms that it got the
    // answer: one that reads "OK" too late has already opened its own
    // window, and leaves without confirming. A start of an older version
    // never confirms: its files count on the answer. From the moment they
    // are read until they are given out (or the start leaves), they are on
    // their way (handOffsUnderWay(): the window's batch waits for them), and
    // not a moment longer.
    void filesCountOnlyOnceConfirmed()
    {
        const QString key = freshKey();
        SingleInstance first(key);
        QCOMPARE(first.start({}), Role::Primary);
        QSignalSpy received(&first, &SingleInstance::filesReceived);
        QList<bool> underWayAsGiven;
        connect(&first, &SingleInstance::filesReceived, this,
                [&] { underWayAsGiven.append(first.handOffsUnderWay()); });
        QVERIFY(!first.handOffsUnderWay());

        auto talk = [key](const QByteArray &message, bool confirm, int confirmAfterMs = 0) {
            return std::async(std::launch::async, [key, message, confirm, confirmAfterMs] {
                QLocalSocket socket;
                socket.connectToServer(key);
                if (!socket.waitForConnected(2000) || socket.write(message) < 0 || !socket.waitForBytesWritten(2000))
                    return QByteArray("no connection");
                // Read what is here first: on Windows the answer can come in
                // while the message is still being written (sendTo()).
                QByteArray answer = socket.readAll();
                while (!answer.contains('\n') && socket.waitForReadyRead(2000))
                    answer += socket.readAll();
                if (confirm) {
                    QThread::msleep(confirmAfterMs);
                    socket.write("ACK\n");
                    socket.waitForBytesWritten(2000);
                    socket.waitForDisconnected(2000);
                }
                return answer;
            });
        };
        auto wait = [](std::future<QByteArray> &f) {
            while (f.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                QTest::qWait(5);
            return f.get();
        };

        auto gaveUp = talk(SingleInstance::encode({QStringLiteral("/gave-up.mp4")}), false);
        QCOMPARE(wait(gaveUp), QByteArray("OK\n"));
        QTRY_VERIFY2(!first.handOffsUnderWay(), "a start that left without confirming brings nothing");
        QTest::qWait(100);
        QCOMPARE(received.size(), 0);

        // Slow to confirm: on its way meanwhile.
        auto confirmed = talk(SingleInstance::encode({QStringLiteral("/confirmed.mp4")}), true, 300);
        QTRY_VERIFY(first.handOffsUnderWay());
        QCOMPARE(received.size(), 0);
        QCOMPARE(wait(confirmed), QByteArray("OK\n"));
        QTRY_COMPARE(received.size(), 1);
        QCOMPARE(received.at(0).at(0).toStringList(), QStringList{QStringLiteral("/confirmed.mp4")});
        QCOMPARE(underWayAsGiven, QList<bool>{false});

        auto older = talk("VP1\n[\"/older.mp4\"]\n", false);
        QCOMPARE(wait(older), QByteArray("OK\n"));
        QTRY_COMPARE(received.size(), 2);
        QCOMPARE(received.at(1).at(0).toStringList(), QStringList{QStringLiteral("/older.mp4")});
        QCOMPARE(underWayAsGiven, (QList<bool>{false, false}));
        QTRY_VERIFY(!first.handOffsUnderWay());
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
    // the next start takes it over. The crash is real: a copy of this test
    // program becomes the primary instance and is killed.
    void staleLockAfterCrash()
    {
        const QString key = freshKey();
        auto crashed = child(QStringLiteral("hold"), key);
        QVERIFY(crashed->waitForReadyRead(15000));
        QCOMPARE(crashed->readLine().trimmed(), QByteArray("primary"));
        QVERIFY(QFile::exists(SingleInstance(key).lockFilePath()));
        crashed->kill();   // no clean-up: the lock (and on Linux and macOS the socket) stays
        QVERIFY(processwait::waitEnded(*crashed, 10000));
        QVERIFY(QFile::exists(SingleInstance(key).lockFilePath()));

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
    // Real processes, as Explorer starts them: copies of this test program.
    void racingStartsEndUpInOneWindow()
    {
        const QString key = freshKey();
        constexpr int kStarts = 6;
        std::vector<std::unique_ptr<QProcess>> starts;
        for (int i = 0; i < kStarts; ++i)
            starts.push_back(child(QStringLiteral("race"), key, kStarts - 1));
        int primaries = 0, sent = 0;
        QByteArray primaryReport;
        for (auto &p : starts) {
            QVERIFY(processwait::waitEnded(*p, 40000));
            const QByteArray out = p->readAll();
            if (out.startsWith("primary")) {
                ++primaries;
                primaryReport = out;
            } else if (out.startsWith("sent")) {
                ++sent;
            } else {
                QFAIL(qPrintable(QStringLiteral("a start reported: ") + QString::fromUtf8(out)));
            }
        }
        QCOMPARE(primaries, 1);
        QCOMPARE(sent, kStarts - 1);
        QVERIFY2(primaryReport.contains("received " + QByteArray::number(kStarts - 1)), primaryReport.constData());
    }

    // A start that comes while the first one is still setting up to listen
    // must be answered too. On Windows QLocalServer::listen() makes the
    // pipe's instances one by one and takes up the starts that connect
    // meanwhile before it returns; those went unanswered, and when no other
    // start came after them, each waited 5 s and opened a window of its own
    // (under Wine, about 1 run in 20 of racingStartsEndUpInOneWindow on a
    // busy machine). Here a start tries to connect over and over from before
    // the first one listens, so on Windows it can come in that moment (under
    // Wine it did in 20 runs of 20). On Linux and macOS listening is one
    // step.
    void startThatComesAsTheFirstBeginsToListenIsAnswered()
    {
        const QString key = freshKey();
        auto early = std::async(std::launch::async, [key] {
            QLocalSocket socket;
            QElapsedTimer timer;
            timer.start();
            for (;;) {
                socket.connectToServer(key);
                if (socket.waitForConnected(1000))
                    break;
                socket.abort();
                if (timer.elapsed() > 10000)
                    return QByteArray("never connected");
            }
            if (socket.write(SingleInstance::encode({QStringLiteral("/early.mp4")})) < 0
                || !socket.waitForBytesWritten(3000))
                return QByteArray("not written");
            QByteArray answer = socket.readAll();   // as sendTo() reads it
            timer.restart();
            while (!answer.contains('\n') && timer.elapsed() < 3000
                   && socket.waitForReadyRead(int(3000 - timer.elapsed())))
                answer += socket.readAll();
            if (answer == "OK\n") {
                socket.write("ACK\n");
                socket.waitForBytesWritten(3000);
                if (socket.state() == QLocalSocket::ConnectedState)
                    socket.waitForDisconnected(3000);
            }
            return answer;
        });
        QThread::msleep(20);   // it is trying
        SingleInstance first(key);
        QCOMPARE(first.start({}), Role::Primary);
        QSignalSpy received(&first, &SingleInstance::filesReceived);
        while (early.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            QTest::qWait(5);
        QCOMPARE(early.get(), QByteArray("OK\n"));
        QTRY_COMPARE(received.size(), 1);
        QCOMPARE(received.at(0).at(0).toStringList(), QStringList{QStringLiteral("/early.mp4")});
    }

    // Explorer starts the app once per selected file. The first one may take
    // seconds to build its window (a cold start on a slow PC) before its
    // event loop runs: the others must still reach it, at once, and not
    // give up and open windows of their own. Here the primary's thread is
    // kept busy (no events) for up to 7 s, longer than a start waits for an
    // answer; the hand-off must finish while it is busy.
    void slowStartingPrimaryStillGetsEveryFile()
    {
        const QString key = freshKey();
        SingleInstance first(key);
        QCOMPARE(first.start({QStringLiteral("/first.mp4")}), Role::Primary);

        auto later = [key](const QString &file) {
            return std::async(std::launch::async, [key, file] {
                SingleInstance other(key);
                return other.start({file});
            });
        };
        auto second = later(QStringLiteral("/second.mp4"));
        auto third = later(QStringLiteral("/third.mp4"));
        // "Building the window": this thread runs no events meanwhile.
        QElapsedTimer busy;
        busy.start();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(7);
        QCOMPARE(second.wait_until(deadline), std::future_status::ready);
        QCOMPARE(third.wait_until(deadline), std::future_status::ready);
        QCOMPARE(second.get(), Role::Sent);
        QCOMPARE(third.get(), Role::Sent);
        QVERIFY2(busy.elapsed() < 3000, "the later starts must not wait for the window");

        // Events may run before the window connects (a dialog, say): the
        // files wait for it. Once it is up, both arrive, each once.
        QTest::qWait(50);
        QSignalSpy received(&first, &SingleInstance::filesReceived);
        QTRY_COMPARE(received.size(), 2);
        QStringList got{received.at(0).at(0).toStringList().value(0), received.at(1).at(0).toStringList().value(0)};
        got.sort();
        QCOMPARE(got, (QStringList{QStringLiteral("/second.mp4"), QStringLiteral("/third.mp4")}));
        QTest::qWait(100);
        QCOMPARE(received.size(), 2);
    }

    // On Windows a start can hear the running player's answer before it hears
    // that its files were written: Qt learns of the write on a thread-pool
    // thread, which can run late on a busy PC, and takes in the answer while
    // it waits for it (QLocalSocket::waitForBytesWritten()). The start must
    // take that answer at once, not wait for another until it gives up
    // (5 s): of several files opened together, one then joined the window
    // that much later (the PC's run of 20 December 2026, 2 in 30 of
    // slowStartingPrimaryStillGetsEveryFile). The stand-in answers at once
    // and takes the files 200 ms later, which on Windows makes this order
    // (under Wine, every run without the fix took 5.2 s). On Linux and macOS
    // the start's write goes into the system's buffer as soon as it waits
    // for it, so the answer usually comes after; when the stand-in answers
    // before that, Qt takes the answer in while it waits there too.
    void answerThatCameFirstIsTakenAtOnce()
    {
        const QString key = freshKey();
        AnswersFirst standIn(200);
        QVERIFY2(standIn.listen(key), qPrintable(standIn.errorString()));
        const QStringList files{QStringLiteral("/answered-first.mp4")};
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(startOther(key, files), Role::Sent);
        const qint64 took = timer.elapsed();
        QTRY_COMPARE(standIn.got, SingleInstance::encode(files) + "ACK\n");
        QVERIFY2(took < 3000, qPrintable(QStringLiteral("the start took %1 ms: the answer had come").arg(took)));
    }

    // A first start stuck before its window (a driver that never returns,
    // say) answers early only for a while: after that, a later start gets no
    // answer, opens a window of its own with its file, and the stuck one
    // never takes it. Here the early window is 100 ms and the primary's
    // thread never runs events while the later start tries.
    void stuckFirstStartStopsTakingFiles()
    {
        const QString key = freshKey();
        SingleInstance first(key);
        first.setEarlyAnswerWindow(100);
        QCOMPARE(first.start({}), Role::Primary);
        QThread::msleep(120);   // stuck: no events, past the early window

        auto later = std::async(std::launch::async, [key] {
            SingleInstance other(key);
            other.setAnswerTimeout(200);
            return other.start({QStringLiteral("/after-stuck.mp4")});
        });
        QCOMPARE(later.wait_for(std::chrono::seconds(5)), std::future_status::ready);
        QCOMPARE(later.get(), Role::Standalone);

        QSignalSpy received(&first, &SingleInstance::filesReceived);
        QTest::qWait(100);   // unstuck at last: the file went elsewhere
        QCOMPARE(received.size(), 0);
    }

    // A running player that is busy (not answering) for longer than a later
    // start waits: that start opens a window of its own with its file, and
    // the busy player must not also play it once it is free again. Either
    // window gets the file, never both.
    void busyPrimaryNeverGetsAFileTwice()
    {
        const QString key = freshKey();
        SingleInstance first(key);
        QCOMPARE(first.start({}), Role::Primary);
        QSignalSpy received(&first, &SingleInstance::filesReceived);
        QTest::qWait(20);   // its event loop has run: it is up and playing

        auto later = std::async(std::launch::async, [key] {
            SingleInstance other(key);
            other.setAnswerTimeout(300);
            return other.start({QStringLiteral("/late.mp4")});
        });
        // Busy (no events) for longer than the later start waits.
        QCOMPARE(later.wait_for(std::chrono::seconds(5)), std::future_status::ready);
        QCOMPARE(later.get(), Role::Standalone);
        QTest::qWait(300);   // free again
        QCOMPARE(received.size(), 0);

        // And it still takes the next start's files.
        QCOMPARE(startOther(key, {QStringLiteral("/next.mp4")}), Role::Sent);
        QTRY_COMPARE(received.size(), 1);
        QCOMPARE(received.at(0).at(0).toStringList(), QStringList{QStringLiteral("/next.mp4")});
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

// The program as a child of the tests above (VP_TEST_CHILD):
//   hold  becomes primary, says "primary" and waits to be killed;
//   race  starts with a file of its own; as primary, waits until
//         VP_TEST_EXPECT files arrived (at most 30 s) and says
//         "primary received <n>"; else says "sent" or "standalone".
static int childMain(int argc, char **argv, const QString &mode)
{
    QCoreApplication app(argc, argv);
    SingleInstance instance(qEnvironmentVariable("VP_TEST_KEY"));
    const SingleInstance::Role role =
        instance.start({QStringLiteral("/clip-%1.mp4").arg(QCoreApplication::applicationPid())}, 20000);
    QTextStream out(stdout);
    if (role == SingleInstance::Role::Sent) {
        out << "sent" << Qt::endl;
        return 0;
    }
    if (role != SingleInstance::Role::Primary) {
        out << "standalone " << instance.errorString() << Qt::endl;
        return 1;
    }
    if (mode == QLatin1String("hold")) {
        out << "primary" << Qt::endl;
        return app.exec();   // until killed
    }
    const int expect = qEnvironmentVariableIntValue("VP_TEST_EXPECT");
    int received = 0;
    QObject::connect(&instance, &SingleInstance::filesReceived, &app, [&] {
        if (++received >= expect)
            QCoreApplication::quit();
    });
    QTimer::singleShot(30000, &app, &QCoreApplication::quit);
    if (expect > 0)
        app.exec();
    out << "primary received " << received << Qt::endl;
    return 0;
}

int main(int argc, char **argv)
{
    const QString mode = qEnvironmentVariable("VP_TEST_CHILD");
    if (!mode.isEmpty())
        return childMain(argc, argv, mode);
    QCoreApplication app(argc, argv);
    TestSingleInstance test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_single_instance.moc"
