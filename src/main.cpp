#include "instance/SingleInstance.h"
#include "player/DiskLooks.h"
#include "player/EngineClose.h"
#include "playlist/FolderScan.h"
#include "player/MediaLength.h"
#include "player/MpvPlayer.h"
#include "player/StartupTrace.h"
#include "ui/ExternalOpen.h"
#include "ui/MainWindow.h"
#include "ui/MediaKeys.h"
#include "ui/Notices.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QIcon>
#include <QSettings>
#include <QTextStream>
#include <QThreadPool>
#include <QSurfaceFormat>
#include <QUrl>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {

/// Runs that a script drives (format tests, install checks) open a window of
/// their own and never hand their files to a player the person has open.
/// VP_INSTANCE_KEY turns the hand-off on anyway, under that key (tests).
bool isScriptedRun(const QCommandLineParser &parser, const QStringList &options)
{
    for (const QString &name : options) {
        if (parser.isSet(name))
            return true;
    }
    return false;
}

/// VP_SETTINGS_DIR: this run keeps its settings (window size and place,
/// volume, decoder notes) in an INI file under that folder, not where a
/// person's own copy keeps them (the registry on Windows, the Mac's
/// preferences, ~/.config on Linux). Every test and script that starts the
/// real app sets it, so a test run never changes what the person's player
/// remembers. Unset, as for everyone else, nothing changes.
void useSettingsDirFromEnvironment()
{
    const QString dir = qEnvironmentVariable("VP_SETTINGS_DIR");
    if (dir.isEmpty())
        return;
    const QString path = QDir(dir).absolutePath();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, path);
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, path + QStringLiteral("/system"));
    qInfo("Settings: kept in %s (VP_SETTINGS_DIR)", qPrintable(QDir::toNativeSeparators(path)));
}

/// VP_TEST_COUNT_PAUSE_US, for the checks that quit the app while it still
/// counts a file's length (tests/tools/quit_during_count.py, run by ctest,
/// the Mac build script and the PC check kit): each count waits this many
/// microseconds at each step (an MP3 frame, an AVI chunk, a RealAudio
/// packet, a Motion JPEG picture), as a big file on a slow drive would make
/// it, so a small sample file counts for seconds on any computer. At most
/// a second a step. Unset, as for everyone else, nothing changes.
void useCountPauseFromEnvironment()
{
    const int us = qEnvironmentVariableIntValue("VP_TEST_COUNT_PAUSE_US");
    if (us <= 0)
        return;
    medialength::setScanPauseForTests(std::min(us, 1000000));
    qInfo("Length counts: %d us a step (VP_TEST_COUNT_PAUSE_US)", std::min(us, 1000000));
}

/// Stands in for the system's media controls: shows nothing, takes no key.
class NoSystemMediaKeys : public mediakeys::Backend
{
public:
    void show(const mediakeys::NowPlaying &) override {}
};

/// VP_NO_SYSTEM_MEDIA_KEYS=1, for the tests that start the real app (and
/// play): this run leaves the system's media controls alone, so a test run
/// on a person's own computer takes neither the keyboard's media keys nor
/// the system's panel of what plays (Windows' media pop-up, the Mac's Now
/// Playing, MPRIS on Linux) from the app they listen with. The window's own
/// keys work as always. Unset, as for everyone else, nothing changes.
void useMediaKeysFromEnvironment()
{
    if (qEnvironmentVariableIntValue("VP_NO_SYSTEM_MEDIA_KEYS") != 1)
        return;
    mediakeys::setBackendFactoryForTests([](WId) { return std::make_unique<NoSystemMediaKeys>(); });
    qInfo("Media keys: the system's are left alone (VP_NO_SYSTEM_MEDIA_KEYS)");
}

/// Windows shows a box of its own, "There is no disk in the drive", when a
/// program looks at a card reader whose card was taken out: the player does
/// once a second while a film waits for its disk (MainWindow::tryStoppedDisk()),
/// and says so itself. Microsoft asks each app to turn that box off at its
/// start (SetErrorMode()); the flags it was started with stay. Before any
/// thread starts, as the setting is the whole process's.
void keepSystemDiskBoxesAway()
{
#ifdef Q_OS_WIN
    SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS);
#endif
}

/// How long the app's end waits, at most, for the looks at files and the
/// counts of a file's length that are still going (finish()). A look on a
/// drive that answers takes well under a millisecond, but for the look at a
/// .ts file for joins (TsJoins.h: up to 16 MB, or 257 places), which stops
/// at its next read (up to 1 MB) as the app quits; a count stops at its
/// next step (a few ms, 50 ms in the quit checks' slow counts). Either
/// takes longer only if a drive that doesn't answer holds it.
constexpr int kLastWaitMs = 500;

/// The app's end, once the window, and the player with it, are gone. Some
/// things may still read from a drive that stopped answering, such as a
/// network share whose server went silent: a playback engine left to close
/// on its own, after the player's wait for it (EngineClose.h), a folder's
/// reading or a look at files, after the window's wait for them
/// (~MainWindow), the looks at a file (why it failed, its size, whether it
/// is gone: DiskLooks.h), which nobody waits for, and which the teardown
/// must not run beside (the drive may answer just then, and the look report
/// to what is being torn down), and a count of a file's length stuck in a
/// read (Qt's global thread pool, which ~QApplication would wait for: as
/// long as the drive does, 20 s to minutes, with the window gone, and the
/// app could not be started again meanwhile, as a new start hands its files
/// to this one).
/// Then the app ends at once, without the rest of its teardown:
/// whatever is worth keeping is already saved (the window's size and place,
/// the volume: ~MainWindow, each QSettings writes as it goes), the
/// single-instance server is closed, and the system frees the rest.
/// Otherwise the app ends as it always did.
int finish(int code)
{
    // Each of these had its wait already.
    const bool engines = engineclose::stillClosing() == 0;
    const bool folders = FolderScan::waitForAllThreads(0);
    // These share one last wait.
    const QDeadlineTimer last(kLastWaitMs);
    const auto left = [&last] { return int(std::max<qint64>(0, last.remainingTime())); };
    const bool looks = engines && folders && disklooks::waitForAll(left());
    const bool allDone = looks && QThreadPool::globalInstance()->waitForDone(left());
    if (allDone)
        return code;
    qWarning("Quitting without waiting for %s, still reading a drive that doesn't answer",
             !engines   ? "the player's engine"
             : !folders ? "a folder's reading"
             : !looks   ? "a look at a file"
                        : "a count of a file's length");
    startuptrace::end();   // _Exit skips the exit that would write the log's last lines
    std::fflush(nullptr);
    std::_Exit(code);
}

} // namespace

int main(int argc, char *argv[])
{
    keepSystemDiskBoxesAway();
    QElapsedTimer sinceStart;   // files given at the start wait from here (ExternalOpen)
    sinceStart.start();
    startuptrace::begin();
#ifdef Q_OS_MACOS
    // macOS only offers modern OpenGL as a 3.2+ core profile; mpv's renderer
    // needs it (the default legacy context is GL 2.1).
    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setVersion(3, 2);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QSurfaceFormat::setDefaultFormat(format);
#endif

    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Video Player"));
    QApplication::setOrganizationName(QStringLiteral("VideoPlayer"));
    QApplication::setApplicationVersion(QStringLiteral(VP_VERSION));
    useSettingsDirFromEnvironment();   // before anything reads a setting
    useCountPauseFromEnvironment();
    useMediaKeysFromEnvironment();
    startuptrace::mark("Qt started");

    // The look (docs/design.md): stylesheet and window icon, compiled in.
    QFile qss(QStringLiteral(":/style/style.qss"));
    if (qss.open(QIODevice::ReadOnly))
        app.setStyleSheet(QString::fromUtf8(qss.readAll()));
#ifndef Q_OS_MACOS
    // Not on macOS: there the app's icon is the Dock's, and setting one here
    // would swap the bundle's icon.icns (with Apple's margins) for this
    // full-bleed picture while the app runs.
    if (QFile::exists(QStringLiteral(":/icons/app.png")))
        QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/app.png")));
#endif
    // Linux: which menu entry the window belongs to
    // (packaging/linux/video-player.desktop), for its icon and name in the
    // desktop's dock. Nothing elsewhere.
    QApplication::setDesktopFileName(QStringLiteral("video-player"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Plays video and audio files."));
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument(QStringLiteral("files"),
                                 QStringLiteral("Files or folders to play. Several play as a drop does: files by name, then folders."),
                                 QStringLiteral("[files...]"));
    const QCommandLineOption exitOnEnd(
        QStringLiteral("exit-on-end"),
        QStringLiteral("Quit after the last file; exit code 1 if any file failed to play."));
    parser.addOption(exitOnEnd);
    const QCommandLineOption mpvOption(
        QStringLiteral("mpv-option"),
        QStringLiteral("Set an mpv property before playing, e.g. ao=null (repeatable; for testing)."),
        QStringLiteral("name=value"));
    parser.addOption(mpvOption);
    QCommandLineOption testHooks(
        QStringLiteral("test-hooks"),
        QStringLiteral("For automated tests: lets a client of mpv's IPC ask for a picture of the video area, skip, "
                       "or press Next or Quit."));
    testHooks.setFlags(QCommandLineOption::HiddenFromHelp);
    parser.addOption(testHooks);
    const QCommandLineOption noticesPath(
        QStringLiteral("notices-path"),
        QStringLiteral("Print where the third-party notices file is; exit code 1 if it is missing "
                       "(for install checks)."));
    parser.addOption(noticesPath);
    const QCommandLineOption newInstance(
        QStringLiteral("new-instance"),
        QStringLiteral("Open a window of its own, even if Video Player is already open."));
    parser.addOption(newInstance);
    parser.process(app);

    if (parser.isSet(noticesPath)) {
        const QString path = Notices::installedPath();
        QTextStream(stdout) << QDir::toNativeSeparators(path) << Qt::endl;
        return !path.isEmpty() && QFileInfo(path).isFile() ? 0 : 1;
    }

    QStringList files;
    for (const QString &arg : parser.positionalArguments()) {
        // Made whole without a look at the disk, which would keep the window
        // away for as long as the file's folder doesn't answer. What may be a
        // link, or mpv's "-", is looked for: a file can have such a name too.
        const QFileInfo info(arg);
        const bool maybeNoPath = arg == QLatin1String("-") || arg.contains(QLatin1String("://")) || QUrl(arg).isLocalFile();
        files.append(maybeNoPath && !info.exists() ? arg : info.absoluteFilePath());
    }

    int code = 0;
    {   // the window, the player and the single-instance server go at its end
        // One window for all opens: if Video Player already runs, it plays
        // these files (SingleInstance), and this start ends here.
        std::unique_ptr<SingleInstance> instance;
        const QString testKey = qEnvironmentVariable("VP_INSTANCE_KEY");
        const bool scripted = isScriptedRun(parser, {QStringLiteral("exit-on-end"), QStringLiteral("mpv-option"),
                                                     QStringLiteral("test-hooks"), QStringLiteral("new-instance")});
        if (!testKey.isEmpty() || !scripted) {
            instance = std::make_unique<SingleInstance>(testKey.isEmpty() ? SingleInstance::defaultKey() : testKey);
            switch (instance->start(files)) {
            case SingleInstance::Role::Sent:
                return 0;
            case SingleInstance::Role::Primary:
                break;
            case SingleInstance::Role::Standalone:
                qWarning("Opening a window of its own: %s", qPrintable(instance->errorString()));
                instance.reset();
                break;
            }
        }

        startuptrace::mark("single-instance check done");
        MainWindow window;
        startuptrace::mark("window made (mpv started)");
        window.setExitOnEnd(parser.isSet(exitOnEnd));
        // VP_PLAIN_OPEN: what is opened plays without the app's defaults, such
        // as the rest of a video's folder (tests of the hand-off from one
        // start to another, which name every file that plays).
        if (qEnvironmentVariableIsEmpty("VP_PLAIN_OPEN"))
            window.useAppDefaults();
        if (parser.isSet(testHooks))
            window.enableTestHooks();
        for (const QString &opt : parser.values(mpvOption)) {
            const qsizetype eq = opt.indexOf(QLatin1Char('='));
            if (eq <= 0) {
                qWarning("Ignoring --mpv-option %s (expected name=value)", qPrintable(opt));
                continue;
            }
            window.player()->setMpvProperty(opt.left(eq), opt.mid(eq + 1));
        }
        // Files from Finder (macOS) and from later starts of the app.
        auto *external = new ExternalOpen(&window);
        external->setStartClock(sinceStart);
        app.installEventFilter(external);
        // The size and place it had last time; or, opened with a video,
        // already at the size that video is fitted to, rather than at the
        // last one's and then, black, at the new one's.
#ifdef Q_OS_MACOS
        const bool fromFinder = files.isEmpty() && !parser.isSet(newInstance);
#else
        const bool fromFinder = false;
#endif
        if (files.size() == 1) {
            window.showForFile(files.first());
            startuptrace::mark("window shown");
        } else if (fromFinder) {
            external->holdWindowForFinder();   // Finder's files come later
        } else {
            window.showRestored();
            startuptrace::mark("window shown");
        }

        if (instance) {
            QObject::connect(instance.get(), &SingleInstance::filesReceived,
                             external, &ExternalOpen::addFromOtherStart);
            // It outlives the window, and so `external`.
            external->setHandOffsUnderWay([single = instance.get()] { return single->handOffsUnderWay(); });
            // With the files of starts that come right after this one: Explorer
            // starts the app once per selected file, all with this one, so
            // the wait for theirs counts from this start (ExternalOpen.h).
            external->addAtStart(files, sinceStart.elapsed());
        } else {
            // Waits for the video surface if needed. Several items in a
            // drop's order, as with the window above (ExternalOpen.h).
            if (files.size() > 1)
                window.openDropped(files);
            else
                window.openFiles(files);
        }

        code = app.exec();
    }
    return finish(code);
}
