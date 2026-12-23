// Files and folders with the names real folders have: accents, Japanese,
// Korean, Cyrillic and Hebrew, emoji (outside Unicode's first plane, so two
// UTF-16 units on Windows), [ ] # % & ' ; = { }, a leading dash, spaces at
// the start and end, several dots, text that looks percent-encoded, and a
// path longer than Windows' old 260-character limit.
//
// Each must open, play and show its own name in every way a file comes in:
//  - the Open dialog and Open Folder (what they hand the window),
//  - a drop of files and a folder,
//  - the command line, as Explorer's "Open with" starts the app, and a
//    second start that hands its files to the open window (the real app,
//    in a process of its own),
// in the folder order a file manager shows (natural, accents beside their
// letter), and a file that can't be played says so under its own name.
// And a name of one character with no ending never hangs the bar.
//
// The same test runs on Linux (CI) and, built for Windows, under Wine
// (scripts/wine/check-wine.py). Needs a display and OpenGL (opt-in:
// -DVP_UI_TESTS=ON). Sound goes nowhere (ao=null).

#include "DragPoint.h"
#include "OwnSettings.h"
#include "ShortWindow.h"
#include "ProcessWait.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "playlist/MediaFiles.h"
#include "playlist/Playlist.h"
#include "ui/ControlBar.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QMimeData>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);
const QString kApp = QStringLiteral(VP_APP_PATH);
// How long a start of the real app may take to load its file. Measured on
// 4 cores beside the whole suite (ctest -j 12) and 4 CPU hogs: the first
// start loads its own file in about 1.2 s (2.2 s beside 12 hogs), and a
// handed-over file loads in about 0.5 s. But once, in a run where the whole
// suite took half again its usual time and this test four times its usual
// time, the first start didn't load its file within 20 s; nothing on its
// way there waits that long. A file that is lost never shows up however
// long the wait, so a wider limit costs time only on a failure, and the
// waits end at once if the app exits.
constexpr int kStartMs = 60000;

QString data(const QString &name)
{
    return kData + QLatin1Char('/') + name;
}

// macOS file systems may hand names back decomposed (e + combining acute):
// compare names in one form.
QString nfc(const QString &s)
{
    return s.normalized(QString::NormalizationForm_C);
}

QStringList nfc(const QStringList &list)
{
    QStringList out;
    for (const QString &s : list)
        out.append(nfc(s));
    return out;
}

// A drag and drop from a file manager, as tst_window sends it.
void drop(QWidget *target, const QStringList &paths)
{
    QMimeData mime;
    QList<QUrl> urls;
    for (const QString &p : paths)
        urls.append(QUrl::fromLocalFile(p));
    mime.setUrls(urls);
    const QPointF pos(target->width() / 2.0, target->height() / 2.0);
    QDragEnterEvent enter(dragPoint(pos), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(target, &enter);
    QVERIFY(enter.isAccepted());
    QDropEvent dropEvent(pos, Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(target, &dropEvent);
    QVERIFY(dropEvent.isAccepted());
}

// The files mpv was asked to open, in order, from its own log file (UTF-8 on
// every system; the app's console output on Windows is in the local code
// page, which has no emoji).
QStringList loadedInMpvLog(const QString &logFile)
{
    QFile f(logFile);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const QString text = QString::fromUtf8(f.readAll());
    static const QRegularExpression re(QStringLiteral("Run command: loadfile, .*?args=\\[url=\"((?:[^\"\\\\]|\\\\.)*)\""));
    QStringList out;
    for (auto it = re.globalMatch(text); it.hasNext();) {
        // mpv's log writes a backslash in a string as two.
        const QString logged = it.next().captured(1);
        QString path;
        for (qsizetype i = 0; i < logged.size(); ++i) {
            if (logged.at(i) == QLatin1Char('\\') && i + 1 < logged.size())
                ++i;
            path.append(logged.at(i));
        }
        path = QDir::fromNativeSeparators(path);
        // A long path goes to mpv on Windows with the "\\?\" prefix
        // (MpvPlayer::pathForMpv()): compare the path itself.
        if (path.startsWith(QLatin1String("//?/UNC/")))
            path = QLatin1String("//") + path.mid(8);
        else if (path.startsWith(QLatin1String("//?/")))
            path = path.mid(4);
        out.append(nfc(path));
    }
    return out;
}

} // namespace

class TestOddNames : public QObject
{
    Q_OBJECT

    QTemporaryDir m_root;
    QString m_folder;        // the odd folder: its files and a subfolder
    QStringList m_inFolder;  // its files, in the order a file manager lists them
    QString m_extra;         // the subfolder's file (plays after the folder's own)
    QString m_longPath;      // a file whose path is over 260 characters
    QStringList m_loose;     // odd files outside the folder, for drops
    std::unique_ptr<MainWindow> m_window;

    void put(const QString &path, const QString &sample)
    {
        QVERIFY2(QDir().mkpath(QFileInfo(path).absolutePath()), qPrintable(path));
        QVERIFY2(QFile::copy(data(sample), path), qPrintable(path));
        QVERIFY2(QFileInfo::exists(path), qPrintable(path));
    }

    void waitLoaded(const QString &path)
    {
        QTRY_COMPARE_WITH_TIMEOUT(nfc(m_window->player()->currentFile()), nfc(path), 15000);
        // Opened and decoding: the playing position moves.
        QTRY_VERIFY_WITH_TIMEOUT(m_window->player()->position() > 0.05, 15000);
    }

    QProcessEnvironment appEnv(const QString &key) const
    {
        QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
        e.insert(QStringLiteral("VP_INSTANCE_KEY"), key);
        e.insert(QStringLiteral("VP_PLAIN_OPEN"), QStringLiteral("1"));
        e.insert(QStringLiteral("VP_SETTINGS_DIR"), m_root.filePath(QStringLiteral("app-settings")));
        // The system's media keys and panel stay the person's (main.cpp).
        e.insert(QStringLiteral("VP_NO_SYSTEM_MEDIA_KEYS"), QStringLiteral("1"));
        return e;
    }

    // The real app, given `files` on its command line as Explorer gives them
    // (with the system's own separators), with mpv's log in `mpvLog`; and,
    // if `startupLog` is named, its start-up timing log there
    // (VP_STARTUP_LOG).
    std::unique_ptr<QProcess> startApp(const QString &key, const QStringList &options, const QStringList &files,
                                       const QString &startupLog = {})
    {
        auto p = std::make_unique<QProcess>();
        QProcessEnvironment env = appEnv(key);
        if (!startupLog.isEmpty())
            env.insert(QStringLiteral("VP_STARTUP_LOG"), QDir::toNativeSeparators(startupLog));
        p->setProcessEnvironment(env);
        p->setProcessChannelMode(QProcess::MergedChannels);
        QStringList args{QStringLiteral("--mpv-option"), QStringLiteral("ao=null")};
        args += options;
        for (const QString &f : files)
            args.append(QDir::toNativeSeparators(f));
        p->start(kApp, args);
        return p;
    }

    // Waits until mpv's log names `count` files, for up to `timeoutMs`,
    // and says how long that took (how near its limit a loaded machine
    // comes). If it doesn't happen, `why` says what the app did meanwhile:
    // still running or gone (with its exit code), what it printed, and what
    // mpv's log holds, so a failure tells a slow start from a lost file.
    static bool waitForLoads(QProcess *app, const QString &log, int count, int timeoutMs, const char *what,
                             QString *why)
    {
        QElapsedTimer timer;
        timer.start();
        while (loadedInMpvLog(log).size() < count && timer.elapsed() < timeoutMs) {
            if (app->state() == QProcess::NotRunning)
                break;
            QTest::qWait(50);
        }
        const QStringList loaded = loadedInMpvLog(log);
        if (loaded.size() >= count) {
            qInfo("%s: after %lld ms", what, qint64(timer.elapsed()));
            return true;
        }
        const QFileInfo info(log);
        *why = QStringLiteral("%1: %2 of %3 files loaded after %4 ms; the app %5; mpv's log %6\n--- the app printed:\n%7")
                   .arg(QString::fromUtf8(what))
                   .arg(loaded.size())
                   .arg(count)
                   .arg(timer.elapsed())
                   .arg(app->state() == QProcess::NotRunning
                            ? QStringLiteral("exited (status %1, code %2)").arg(int(app->exitStatus())).arg(app->exitCode())
                            : QStringLiteral("is still running"))
                   .arg(info.exists() ? QStringLiteral("has %1 bytes").arg(info.size()) : QStringLiteral("doesn't exist"))
                   .arg(QString::fromLocal8Bit(app->readAll()));
        return false;
    }

    // Waits until the app's start-up timing log says its files from outside
    // were opened as one batch ("batch complete", ExternalOpen::flush()).
    // Until then, files another start hands over join that batch, and a
    // batch of several starts' files plays in a drop's order, by name, not
    // as each start gave them. mpv's log alone can't tell: a start's own
    // single file is asked of mpv at once, while the batch still waits for
    // others (MainWindow::openAheadFromOutside()).
    static bool waitForBatch(QProcess *app, const QString &startupLog, int timeoutMs, QString *why)
    {
        QElapsedTimer timer;
        timer.start();
        const auto opened = [&startupLog] {
            QFile f(startupLog);
            return f.open(QIODevice::ReadOnly) && f.readAll().contains(": batch complete");
        };
        while (!opened() && timer.elapsed() < timeoutMs) {
            if (app->state() == QProcess::NotRunning)
                break;
            QTest::qWait(20);
        }
        if (opened()) {
            qInfo("the first start's batch opened: after %lld ms more", qint64(timer.elapsed()));
            return true;
        }
        QFile f(startupLog);
        *why = QStringLiteral("the first start's batch didn't open within %1 ms; the app %2; its timing log:\n%3")
                   .arg(timer.elapsed())
                   .arg(app->state() == QProcess::NotRunning ? QStringLiteral("exited") : QStringLiteral("still runs"))
                   .arg(f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QStringLiteral("(none)"));
        return false;
    }

    // The app was to end on its own and hasn't within `waitedMs`: what it
    // printed so far, its own log of each step (VP_STARTUP_LOG: the batch
    // from outside, the folder's reading, each file asked of mpv, started,
    // opened and shown) and mpv's own lines for each file (loadfile, the
    // hooks it waits on, start, end) with its warnings, errors and last
    // lines. So a rare hang on CI can be told from its log alone: a file
    // never asked for, one that mpv didn't start or end, a hook mpv still
    // waits on, or an end the app didn't act on. (Read while it still runs:
    // the caller stops it after.)
    static QString notEnded(QProcess *app, qint64 waitedMs, const QString &mpvLog, const QString &trace)
    {
        const auto text = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
        };
        const auto tail = [](const QStringList &lines, qsizetype n) {
            return lines.mid(std::max<qsizetype>(0, lines.size() - n)).join(QLatin1Char('\n'));
        };
        const QStringList mpvAll = text(mpvLog).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        static const QRegularExpression wanted(
            QStringLiteral("\\]\\[[ew]\\]\\[|\\[cplayer\\] (Run command: loadfile|Running hook|Opening done|"
                           "Starting playback|playback restart complete|EOF code|finished playback|"
                           "Terminating demuxers|Exiting|Command '|.*idle)"));
        QStringList mpvSteps;
        for (const QString &line : mpvAll) {
            if (wanted.match(line).hasMatch())
                mpvSteps.append(line);
        }
        const QStringList steps = text(trace).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        return QStringLiteral("the app still runs %1 ms after its start (pid %2)"
                              "\n--- it printed:\n%3"
                              "\n--- its steps (VP_STARTUP_LOG):\n%4"
                              "\n--- mpv's steps, warnings and errors (of %5 lines in its log):\n%6"
                              "\n--- the end of mpv's log:\n%7")
            .arg(waitedMs)
            .arg(app->processId())
            .arg(QString::fromLocal8Bit(app->readAll()).trimmed(),
                 steps.isEmpty() ? QStringLiteral("(none)") : tail(steps, 120))
            .arg(mpvAll.size())
            .arg(mpvSteps.isEmpty() ? QStringLiteral("(none)") : tail(mpvSteps, 150),
                 mpvAll.isEmpty() ? QStringLiteral("(no log)") : tail(mpvAll, 40));
    }

    static void stop(QProcess *p)
    {
        if (p->state() == QProcess::NotRunning)
            return;
        p->terminate();
        if (!processwait::waitEnded(*p, 5000)) {
            p->kill();
            processwait::waitEnded(*p, 5000);
        }
    }

private slots:
    void initTestCase()
    {
#ifdef Q_OS_MACOS
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        format.setVersion(3, 2);
        format.setProfile(QSurfaceFormat::CoreProfile);
        QSurfaceFormat::setDefaultFormat(format);
#endif
        ownsettings::use(QStringLiteral("tst_odd_names"));
        QVERIFY(m_root.isValid());
        const QString root = QDir(m_root.path()).absolutePath();

        m_folder = root + QStringLiteral("/Café – 日本語 [1080p] #1 & 100% ; it's {x}");
        // In the order a file manager lists them: a space or a symbol
        // first, then a digit, then letters, case and accents aside.
        const QList<QPair<QString, QString>> files{
            {QStringLiteral(" leading and trailing space .mp4"), QStringLiteral("clip_160x90.mp4")},
            {QStringLiteral("-leading dash.mp4"), QStringLiteral("clip_160x90.mp4")},
            {QStringLiteral("%41%20 not encoded #hash.mp4"), QStringLiteral("clip_160x90.mp4")},
            {QStringLiteral("100% & 'quotes'; a=b.mp4"), QStringLiteral("clip_160x90.mp4")},
            {QStringLiteral("Café – 日本語 [1080p] #1.mkv"), QStringLiteral("clip_160x90.mp4")},
            {QStringLiteral("Élan vital.flac"), QStringLiteral("tone.flac")},
            {QStringLiteral("several.dots.in.name.v2.0.mp3"), QStringLiteral("tone.mp3")},
            {QStringLiteral("Ünï 🎹 tune.mid"), QStringLiteral("tune.mid")},
            {QStringLiteral("Ünïcødé ✨ 🎬.mp4"), QStringLiteral("clip_160x90.mp4")},
            {QStringLiteral("Привет, мир — שלום عربي.opus"), QStringLiteral("tone.opus")},
            {QStringLiteral("한국어 영화.m4a"), QStringLiteral("tone.m4a")},
        };
        for (const auto &[name, sample] : files) {
            put(m_folder + QLatin1Char('/') + name, sample);
            m_inFolder.append(m_folder + QLatin1Char('/') + name);
        }
        m_extra = m_folder + QStringLiteral("/Extras ✨ [x]/Bonus #2 – é.mp4");
        put(m_extra, QStringLiteral("clip_160x90.mp4"));
        // Not media: a folder never lists it.
        put(m_folder + QStringLiteral("/notes ✨.txt"), QStringLiteral("not_media.txt"));

        // Over 260 characters (Windows' MAX_PATH), every name well under
        // the 255 a file system allows.
        QString longDir = root + QStringLiteral("/Long ✨ folder");
        while (longDir.size() < 300)
            longDir += QStringLiteral("/A rather long folder name – Ünïcødé ✨ 0123456789");
        m_longPath = longDir + QStringLiteral("/Long path – é #1.mp4");
        put(m_longPath, QStringLiteral("clip_160x90.mp4"));
        QVERIFY(m_longPath.size() > 300);

        m_loose = {root + QStringLiteral("/Zoë [2160p] #2.mp4"), root + QStringLiteral("/émission 10.mp3"),
                   root + QStringLiteral("/émission 9.mp3")};
        put(m_loose[0], QStringLiteral("clip_160x90.mp4"));
        put(m_loose[1], QStringLiteral("tone.mp3"));
        put(m_loose[2], QStringLiteral("tone.mp3"));
    }

    void cleanupTestCase()
    {
        ownsettings::remove();
    }

    void init()
    {
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        // Shorter on Linux CI, at the same width: half the pixels to draw
        // in software (ShortWindow.h).
        shortwindow::apply(m_window.get());
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        auto *video = m_window->findChild<MpvVideoWidget *>();
        QVERIFY(video);
        QTRY_VERIFY_WITH_TIMEOUT(video->isReady() || video->hasFailed(), 10000);
    }

    void cleanup()
    {
        m_window.reset();
    }

    // Each file, picked in the Open dialog on its own: it plays, and the
    // title, the bar and the playlist show its name as it is.
    void eachOddFilePlays_data()
    {
        QTest::addColumn<QString>("path");
        for (const QString &f : std::as_const(m_inFolder))
            QTest::newRow(qPrintable(QFileInfo(f).fileName())) << f;
        QTest::newRow("subfolder") << m_extra;
        QTest::newRow("path over 260 characters") << m_longPath;
    }
    void eachOddFilePlays()
    {
        QFETCH(QString, path);
        QSignalSpy failed(m_window->player(), &MpvPlayer::loadFailed);
        m_window->openDropped({path});   // what the Open dialog hands over
        waitLoaded(path);
        QVERIFY2(failed.isEmpty(), failed.isEmpty() ? "" : qPrintable(failed.first().at(1).toString()));
        const QString name = QFileInfo(path).fileName();
        QCOMPARE(nfc(m_window->windowTitle()), nfc(name + QStringLiteral(" — Video Player")));
        QVERIFY2(nfc(m_window->controls()->nowPlaying()).contains(nfc(name)),
                 qPrintable(m_window->controls()->nowPlaying()));
        QCOMPARE(nfc(m_window->playlist()->data(m_window->playlist()->index(0), Qt::DisplayRole).toString()),
                 nfc(name));
    }

    // A file whose whole name is one character ("a", with no ending) froze
    // the window for good: Qt never shortens such a name, and the bar waited
    // for it to get shorter. In every room too small for the whole text, the
    // bar shows the place in the list, or nothing where a name stands alone.
    void nameOfOneCharacterNeverHangsTheBar()
    {
        // This thread is the one that would hang, so another ends the test.
        std::promise<void> done;
        std::thread watchdog([ended = done.get_future()] {
            if (ended.wait_for(std::chrono::seconds(10)) == std::future_status::timeout)
                qFatal("ControlBar::fitText() hangs on a file name of one character");
        });
        const QFontMetrics fm(m_window->controls()->font());
        const QString place = QStringLiteral("3 of 8");
        QStringList wrong;
        for (const QString &name : {QStringLiteral("a"), QStringLiteral("7"), QStringLiteral("日")}) {
            for (const QString &before : {QString(), place + QStringLiteral(" · ")}) {
                const QString text = before + name;
                for (int room = 1; room < fm.horizontalAdvance(text); ++room) {
                    const bool placeFits = !before.isEmpty() && fm.horizontalAdvance(place) <= room;
                    const QString shown = ControlBar::fitText(fm, text, name, room);
                    if (shown != (placeFits ? place : QString()))
                        wrong.append(QStringLiteral("\"%1\" in %2 px: \"%3\"").arg(text).arg(room).arg(shown));
                }
            }
        }
        done.set_value();
        watchdog.join();
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join(QLatin1Char('\n'))));
    }

    // Open Folder: the folder's media files in a file manager's order, then
    // its subfolder's; the first plays.
    void oddFolderOpensInOrder()
    {
        m_window->openFiles({m_folder});
        QTRY_COMPARE(nfc(m_window->playlist()->files()), nfc(m_inFolder + QStringList{m_extra}));
        waitLoaded(m_inFolder.first());
    }

    // A drop of odd files and the odd folder on the empty window: the loose
    // files first, in name order ("émission 9" before "émission 10", both
    // before "Zoë"), then the folder's.
    void dropOfOddFilesAndFolder()
    {
        drop(m_window.get(), {m_folder, m_loose[0], m_loose[1], m_loose[2]});
        const QStringList expected = QStringList{m_loose[2], m_loose[1], m_loose[0]} + m_inFolder + QStringList{m_extra};
        QTRY_COMPARE(nfc(m_window->playlist()->files()), nfc(expected));
        waitLoaded(m_loose[2]);
    }

    // A file that isn't media, under an odd name, and one that has gone:
    // the message names each as it is, and says why.
    void unplayableOddFileSaysSoByName()
    {
        const QString broken = m_root.filePath(QStringLiteral("Ünï ✨ broken #3 & 50%.mp4"));
        put(broken, QStringLiteral("not_media.txt"));
        m_window->openFiles({broken});
        QTRY_VERIFY_WITH_TIMEOUT(nfc(m_window->controls()->message())
                                     .startsWith(nfc(QStringLiteral("Can't play Ünï ✨ broken #3 & 50%.mp4: "))),
                                 15000);
        QCOMPARE(m_window->playlist()->count(), 1);

        const QString gone = m_root.filePath(QStringLiteral("Gone – 日本語 #4.mp4"));
        put(gone, QStringLiteral("clip_160x90.mp4"));
        m_window->openFiles({m_inFolder.first(), gone});
        waitLoaded(m_inFolder.first());
        QVERIFY(QFile::remove(gone));
        m_window->player()->setMpvProperty(QStringLiteral("time-pos"), 1.9);   // on to the next
        QTRY_COMPARE_WITH_TIMEOUT(nfc(m_window->controls()->message()),
                                  nfc(QStringLiteral("Can't play Gone – 日本語 #4.mp4: the file is no longer there")),
                                  15000);
    }

    // The real app, started as Explorer starts it for a few files and a
    // folder dropped on its shortcut (paths on one command line, with the
    // system's own separators, the grabbed one first): every one plays to
    // its end, in a drop's order (media::orderDroppedItems(): loose files by
    // name, then the folder), and the app exits 0. Then a second start
    // hands odd names to the open window, which plays them in that order.
    void commandLineAndSecondStart()
    {
        QVERIFY2(QFileInfo(kApp).isExecutable(), qPrintable(kApp));
        const QString log1 = m_root.filePath(QStringLiteral("mpv-cmdline.log"));
        const QString trace1 = m_root.filePath(QStringLiteral("startup-cmdline.log"));
        const QStringList given{m_inFolder[8], m_longPath, m_folder + QStringLiteral("/Extras ✨ [x]")};
        auto app = startApp(QStringLiteral("vp-odd-") + QUuid::createUuid().toString(QUuid::Id128).left(12),
                            {QStringLiteral("--exit-on-end"), QStringLiteral("--mpv-option"), QStringLiteral("speed=8"),
                             QStringLiteral("--mpv-option"), QStringLiteral("log-file=") + log1},
                            given, trace1);
        QElapsedTimer played;
        played.start();
        if (!processwait::waitEnded(*app, 60000)) {
            const QString why = notEnded(app.get(), played.elapsed(), log1, trace1);
            stop(app.get());
            QFAIL(qPrintable(why));
        }
        qInfo("three files from the command line, played at speed 8: the app ended after %lld ms",
              qint64(played.elapsed()));
        const QString out = QString::fromLocal8Bit(app->readAll());
        QVERIFY2(app->exitStatus() == QProcess::NormalExit && app->exitCode() == 0, qPrintable(out));
        QStringList order = media::orderDroppedItems(given);
        QVERIFY2(order != given, "the files must come in another order than a drop's");
        order.replace(order.indexOf(given.last()), m_extra);   // the folder: its one file
        QCOMPARE(loadedInMpvLog(log1), nfc(order));

        // A second start while it plays: its odd files go to the open window.
        const QString key = QStringLiteral("vp-odd-") + QUuid::createUuid().toString(QUuid::Id128).left(12);
        const QString log2 = m_root.filePath(QStringLiteral("mpv-handoff.log"));
        const QString trace = m_root.filePath(QStringLiteral("startup-handoff.log"));
        auto first = startApp(key,
                              {QStringLiteral("--mpv-option"), QStringLiteral("loop-file=inf"),
                               QStringLiteral("--mpv-option"), QStringLiteral("log-file=") + log2},
                              {m_inFolder[4]}, trace);
        QString why;
        QVERIFY2(waitForLoads(first.get(), log2, 1, kStartMs, "the first start's own file", &why), qPrintable(why));
        QCOMPARE(loadedInMpvLog(log2).first(), nfc(m_inFolder[4]));
        // A second start while the first still gathers its batch (Explorer
        // starting the app once per selected file) joins it, in name order:
        // tst_open_files and tst_launch test that. This one is a later start,
        // so it waits for the first's batch to open.
        QVERIFY2(waitForBatch(first.get(), trace, kStartMs, &why), qPrintable(why));

        const QStringList handed{m_inFolder[9], m_inFolder[3]};
        const QString firstByName = media::orderDroppedItems(handed).first();
        QVERIFY2(firstByName != handed.first(), "the files must come in another order than a drop's");
        auto second = startApp(key, {}, handed);
        const bool ended = processwait::waitEnded(*second, kStartMs);
        const QString secondOut = QString::fromLocal8Bit(second->readAll());
        QVERIFY2(ended, qPrintable(QStringLiteral("the second start still runs:\n") + secondOut));
        QVERIFY2(second->exitCode() == 0, qPrintable(secondOut));
        QVERIFY2(waitForLoads(first.get(), log2, 2, kStartMs, "the second start's file, in the first", &why),
                 qPrintable(why));
        QCOMPARE(loadedInMpvLog(log2).at(1), nfc(firstByName));   // the first by name plays first
        QCOMPARE(first->state(), QProcess::Running);
        stop(first.get());
    }
};

QTEST_MAIN(TestOddNames)
#include "tst_odd_names.moc"
