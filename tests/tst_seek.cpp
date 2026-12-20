// How quickly the picture follows a seek, in the real window: the arrow keys
// (one press, Shift for 30 s, a key held down), a click on the seek bar and a
// drag of its handle. Each time is from the input to the first new picture
// drawn on screen (mpv's playback-restart, and the frame the video widget
// drew for it; see PictureWatch).
//
// Two ways to run it:
//   * As a test (ctest, CI): on the small clips in tests/data, with limits
//     loose enough for a slow shared machine but far below what a broken
//     seek costs (see docs/seeking.md).
//   * As a measurement: VP_SEEK_FILES=a.mkv,b.ts,... runs every scenario on
//     those files and prints a table (and, with VP_SEEK_REPORT=out.jsonl,
//     one JSON line per scenario). Nothing fails then; docs/seeking.md
//     has the files we measure with and what each number means.
//
// Needs a display and OpenGL (-DVP_UI_TESTS=ON; under xvfb-run on Linux).
// Sound goes nowhere (ao=null).

#include "KeysActive.h"
#include "OwnSettings.h"
#include "ShortWindow.h"
#include "Skip.h"
#include "player/MpvPlayer.h"
#include "player/MpvVideoWidget.h"
#include "ui/ControlBar.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QCursor>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QSettings>
#include <QSlider>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <utility>

namespace {

const QString kData = QStringLiteral(VP_TEST_DATA_DIR);
const char *const kNotActive = "the window can't be made active here (macOS left Terminal active), so its keys don't reach it";

/// One picture shown after a seek: when (ms since the clock started) and
/// the time in the file that mpv says it shows.
struct Picture {
    qint64 at;
    double pos;
    qint64 restartAt = -1;   ///< when mpv said the seek was done
    size_t look = 0;         ///< a hash of what was on screen (VP_SEEK_PIXELS)
};

/// Watches the window for new pictures after seeks.
///
/// A picture counts once mpv says the seek is done (playback-restart) and
/// the video widget has drawn, through its own paint, every frame mpv asked
/// it to draw. Only those frames count: never a repaint of the window for
/// something else (the seek bar, the time), and never one this watch asks
/// for, which would hide a widget that stops drawing mpv's frames and leaves
/// the old picture on screen.
class PictureWatch : public QObject
{
public:
    PictureWatch(MainWindow *window)
        : m_player(window->player())
        , m_video(window->findChild<MpvVideoWidget *>())
    {
        m_pixels = qEnvironmentVariableIsSet("VP_SEEK_PIXELS");
        m_answered = m_video->framesAnswered();
        connect(m_player, &MpvPlayer::playbackRestarted, this, [this] {
            m_restartAt = m_clock.elapsed();
            // Where the seek landed. Not read from mpv at the picture: that
            // waits for mpv to finish the next seek, which held this thread
            // (and the input it should be measuring) for 0.2 s at a time.
            m_restartPos = m_player->shownPosition();
            ++m_restarts;
            // Sound alone (no picture to draw): the seek is heard once mpv
            // has restarted playback there.
            if (m_soundOnly) {
                record(m_restartAt);
                return;
            }
            // mpv sends playback-restart only after this widget has drawn the
            // seek's picture (it waits up to 0.2 s for that: "first video
            // frame after restart shown"), so the picture is usually on
            // screen already: the last frame drawn for mpv since the restart
            // before. Paused, no frame may follow it. If mpv asked for a frame
            // that isn't drawn yet (it stopped waiting, or a newer one is
            // due), the next frame drawn for mpv is the picture.
            if (m_mpvFrameSinceRestart && m_video->framesAnswered() == m_video->framesAsked())
                record(m_lastMpvFrameAt);
            else
                m_restarted = true;
            m_mpvFrameSinceRestart = false;
        });
        connect(m_video, &QOpenGLWidget::frameSwapped, this, [this] {
            // Only a frame the widget drew for mpv: its paint answered asks.
            const quint64 answered = m_video->framesAnswered();
            if (answered == m_answered)
                return;
            m_answered = answered;
            if (m_restarted) {
                m_restarted = false;
                record(m_clock.elapsed());
            } else {
                m_mpvFrameSinceRestart = true;
                m_lastMpvFrameAt = m_clock.elapsed();
            }
        });
#ifdef Q_OS_MACOS
        m_video->window()->windowHandle()->installEventFilter(this);
#endif
        m_clock.start();
    }

    qint64 now() const { return m_clock.elapsed(); }
    double timePos() const { return m_player->getMpvProperty(QStringLiteral("time-pos")).toDouble(); }

    void clear()
    {
        m_pictures.clear();
        m_restarted = false;
        m_mpvFrameSinceRestart = false;
        m_restarts = 0;
    }
    const QList<Picture> &pictures() const { return m_pictures; }
    int restarts() const { return m_restarts; }
    /// The window was out of sight at some moment (macOS only). macOS draws
    /// nothing in a window that others cover whole: the player lands its
    /// seek all the same, and shows the picture as soon as the window can be
    /// seen, but until then no new picture is there to record.
    bool wasCovered() const { return m_covered; }
    /// Where the watch stands, for a check that failed: the playback-restarts
    /// it saw, whether it waits for a frame drawn for mpv, and the video
    /// widget's frames and way to the screen.
    QString state() const
    {
        return QStringLiteral("%1 playback-restarts; %2; frames asked %3, answered %4; %5%6%7")
            .arg(m_restarts)
            .arg(m_restarted ? QStringLiteral("waiting for the next frame drawn for mpv")
                             : QStringLiteral("waiting for no frame"))
            .arg(m_video->framesAsked())
            .arg(m_video->framesAnswered())
            .arg(m_video->isDirect()
                     ? QStringLiteral("drawn in the native window (%1 frames there)").arg(m_video->framesDrawnDirect())
                     : QStringLiteral("drawn by Qt"))
            .arg(m_video->directPending() ? QStringLiteral(", a change of that pending") : QString())
            .arg(m_covered ? QStringLiteral("; the window was covered at some moment") : QString());
    }
    /// The watch's clock start on QElapsedTimer's reference clock, which
    /// SeekPacing's log lines are on too.
    qint64 startRef() const { return m_clock.msecsSinceReference(); }
    /// A file with no picture: a seek counts at its playback-restart.
    void setSoundOnly(bool soundOnly) { m_soundOnly = soundOnly; }

    /// Waits for the first picture shown at or after `since`; returns it, or
    /// at = -1 after `timeoutMs`.
    Picture waitFirstAfter(qint64 since, int timeoutMs = 20000)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < timeoutMs) {
            for (const Picture &p : m_pictures)
                if (p.at >= since)
                    return p;
            QTest::qWait(2);
        }
        return {-1, 0.0};
    }

    /// Waits until no new picture has come for `quietMs`; returns the last one.
    Picture waitSettled(int quietMs, int timeoutMs = 30000)
    {
        QElapsedTimer t;
        t.start();
        qint64 lastChange = now();
        int count = m_pictures.size();
        while (t.elapsed() < timeoutMs) {
            QTest::qWait(10);
            if (m_pictures.size() != count) {
                count = m_pictures.size();
                lastChange = now();
            } else if (now() - lastChange >= quietMs && !m_restarted && count > 0) {
                break;
            }
        }
        return m_pictures.isEmpty() ? Picture{-1, 0.0} : m_pictures.last();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        // Qt sends this when macOS says the window can't be seen any more,
        // too (elsewhere it is no sign of that, and the tests have a screen
        // of their own).
        if (event->type() == QEvent::Expose && !m_covered && !static_cast<QWindow *>(watched)->isExposed()) {
            m_covered = true;
            qWarning("Another window covered the test's: a picture missing or late from here on may only have been "
                     "out of sight. Leave the Mac alone while this test runs.");
        }
        return QObject::eventFilter(watched, event);
    }

private:
    /// The picture after the latest playback-restart is on screen since `at`.
    void record(qint64 at)
    {
        m_pictures.append({at, m_restartPos, m_restartAt});
        // VP_SEEK_PIXELS=1: what the picture looks like, small, so pictures
        // that only repeat the last one can be told apart from new ones
        // whatever mpv says its time is. (Grabbing draws mpv's frame again,
        // off screen: that draw is not a frame on screen.)
        if (m_pixels) {
            const QImage thumb = m_video->grabFramebuffer().scaled(64, 36).convertToFormat(QImage::Format_RGB32);
            m_pictures.last().look = qHashBits(thumb.constBits(), size_t(thumb.sizeInBytes()));
            m_answered = m_video->framesAnswered();
        }
        if (qEnvironmentVariableIsSet("VP_SEEK_TRACE"))
            qInfo("picture at %lld ms [%lld] (mpv ready at %lld ms), %.3f s", m_pictures.last().at, QDateTime::currentMSecsSinceEpoch() % 100000,
                  m_restartAt, m_pictures.last().pos);
    }

    MpvPlayer *m_player;
    MpvVideoWidget *m_video;
    QElapsedTimer m_clock;
    QList<Picture> m_pictures;
    bool m_covered = false;
    bool m_restarted = false;          // waits for the next frame drawn for mpv
    qint64 m_restartAt = -1;
    double m_restartPos = 0.0;
    quint64 m_answered = 0;            // the widget's framesAnswered() at the last swap
    bool m_mpvFrameSinceRestart = false;
    qint64 m_lastMpvFrameAt = -1;
    bool m_pixels = false;
    int m_restarts = 0;
    bool m_soundOnly = false;
};

/// Checks the player's own pacing of a burst of seeks (a held key), from
/// its seek log (vp.seek, MpvPlayer.cpp; docs/seeking.md), in a way no
/// busy machine can change.
///
/// Each repeat of a held key asks for a keyframe seek. The player sends it
/// to mpv at once, or, while a keyframe seek still runs, keeps it waiting
/// until that seek's picture is there and sends it with that picture
/// (MpvPlayer::seekTo(), endSeek()). Either way it goes in the very call
/// that handles the key or the picture: the player never goes back to its
/// event loop while a seek that could go is still held back. One that
/// paced its seeks more slowly (300 ms after each keyframe picture, or
/// leaving a waiting seek for the next repeat) does. On a busy machine,
/// where every picture comes late anyway, no count of pictures told that
/// apart from a sound player (300 ms more passed 10 runs in 12), and the
/// slower pacing is just what someone scrolling through a film there
/// sees. Here it fails every time, at the first seek it holds back.
///
/// Each log line that leaves a seek to go now (one asked for and not told
/// to wait; a picture, or a wait given up, with a seek waiting behind it)
/// posts a check to the event loop. It fails if, by the time it runs, no
/// seek has been sent (or dropped as passed, or told to wait for something
/// else) since. Lines that close one: "sent", "not made", "waits for".
class SeekPacing
{
public:
    SeekPacing()
    {
        // The log is off unless asked for (QT_LOGGING_RULES): on for this
        // check, and then kept out of the test's output.
        m_shown = QLoggingCategory("vp.seek", QtInfoMsg).isDebugEnabled();
        if (!m_shown)
            QLoggingCategory::setFilterRules(QStringLiteral("vp.seek.debug=true"));
        m_clock.start();
        const std::lock_guard<std::mutex> lock(s_mutex);
        s_self = this;
        m_previous = qInstallMessageHandler(&SeekPacing::handle);
    }
    ~SeekPacing()
    {
        qInstallMessageHandler(m_previous);
        {
            const std::lock_guard<std::mutex> lock(s_mutex);
            s_self = nullptr;
        }
        if (!m_shown)
            QLoggingCategory::setFilterRules(QString());
    }

    int sent() const { return m_sent; }
    /// The log's lines, each with its time in ms from `startRef` on
    /// QElapsedTimer's reference clock (PictureWatch::startRef()), from
    /// `fromMs` on: the last 600 (a drag of 1.5 s logs about 450).
    QStringList lines(qint64 startRef, qint64 fromMs) const
    {
        QStringList out;
        for (const auto &[at, text] : m_lines) {
            if (at - startRef >= fromMs)
                out << QStringLiteral("%1 ms %2").arg(at - startRef).arg(text);
        }
        return out.mid(std::max<qsizetype>(0, out.size() - 600));
    }
    /// Seeks that waited for a keyframe seek's picture and went with it.
    int waited() const { return m_waited; }
    /// The longest time from a picture with a seek waiting behind it to
    /// that seek sent (ms): about 0 when it goes with the picture.
    qint64 longestWaitMs() const { return m_longestWaitMs; }
    /// The log lines after which the player went back to its event loop
    /// with a seek held back, and how long until it went (ms).
    const QStringList &faults() const { return m_faults; }

private:
    enum class Open { None, Asked, Waiting };

    static void handle(QtMsgType type, const QMessageLogContext &context, const QString &message)
    {
        QtMessageHandler previous = nullptr;
        bool swallow = false;
        {
            const std::lock_guard<std::mutex> lock(s_mutex);
            if (s_self) {
                previous = s_self->m_previous;
                if (qstrcmp(context.category, "vp.seek") == 0 && QThread::currentThread() == qApp->thread()) {
                    s_self->line(message);
                    swallow = !s_self->m_shown;
                }
            }
        }
        if (previous && !swallow)
            previous(type, context, message);
    }

    // The player's own words (MpvPlayer.cpp, lcSeek).
    void line(const QString &text)
    {
        const qint64 now = m_clock.elapsed();
        m_lines.append({m_clock.msecsSinceReference() + now, text.trimmed()});
        const bool waitingGoes = text.contains(QLatin1String("the waiting seek goes"));
        const bool closes = text.contains(QLatin1String(" sent: "))
                            || (text.contains(QLatin1String("not made")) && !waitingGoes)
                            || text.contains(QLatin1String("waits for the file's first picture"))
                            || text.contains(QLatin1String("waits for mpv to read"));
        if (text.contains(QLatin1String(" sent: ")))
            ++m_sent;
        if (closes && m_open != Open::None) {
            if (m_open == Open::Waiting) {
                ++m_waited;
                m_longestWaitMs = std::max(m_longestWaitMs, now - m_openAt);
            }
            if (m_late)
                m_faults.last() += QStringLiteral(" (it went %1 ms later)").arg(now - m_openAt);
            m_open = Open::None;
            m_late = false;
        }
        const bool asked = text.contains(QLatin1String(" asked: ")) && !text.contains(QLatin1String("not made"))
                           && !text.contains(QLatin1String("waits for the running keyframe seek"));
        if (!waitingGoes && !asked)
            return;
        m_open = waitingGoes ? Open::Waiting : Open::Asked;
        m_openAt = now;
        m_openLine = text;
        m_late = false;
        const quint64 serial = ++m_serial;
        QMetaObject::invokeMethod(qApp, [serial] {
            const std::lock_guard<std::mutex> lock(s_mutex);
            if (s_self && s_self->m_serial == serial && s_self->m_open != Open::None && !s_self->m_late) {
                s_self->m_late = true;
                s_self->m_faults << s_self->m_openLine.trimmed();
            }
        }, Qt::QueuedConnection);
    }

    inline static std::mutex s_mutex;
    inline static SeekPacing *s_self = nullptr;
    QtMessageHandler m_previous = nullptr;
    bool m_shown = false;
    QElapsedTimer m_clock;
    Open m_open = Open::None;
    qint64 m_openAt = 0;
    QString m_openLine;
    bool m_late = false;
    quint64 m_serial = 0;
    int m_sent = 0;
    int m_waited = 0;
    qint64 m_longestWaitMs = 0;
    QStringList m_faults;
    QList<std::pair<qint64, QString>> m_lines;   // on QElapsedTimer's reference clock
};

double median(QList<double> v)
{
    if (v.isEmpty())
        return -1;
    std::sort(v.begin(), v.end());
    const qsizetype n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

QPoint handleCentre(QSlider *slider)
{
    QStyleOptionSlider opt;
    opt.initFrom(slider);
    opt.orientation = slider->orientation();
    opt.minimum = slider->minimum();
    opt.maximum = slider->maximum();
    opt.sliderPosition = slider->sliderPosition();
    opt.sliderValue = slider->value();
    opt.subControls = QStyle::SC_All;
    return slider->style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, slider).center();
}

/// x in `slider` where the handle's centre sits for `value`.
int xFor(QSlider *slider, int value)
{
    QStyleOptionSlider opt;
    opt.initFrom(slider);
    opt.orientation = slider->orientation();
    opt.minimum = slider->minimum();
    opt.maximum = slider->maximum();
    opt.subControls = QStyle::SC_All;
    const QRect groove = slider->style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderGroove, slider);
    const QRect handle = slider->style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, slider);
    const int span = groove.width() - handle.width();
    return groove.x() + handle.width() / 2
           + QStyle::sliderPositionFromValue(slider->minimum(), slider->maximum(), value, span);
}

/// Results of one scenario on one file.
struct Result {
    QString file;
    QString scenario;
    double firstMs = -1;    ///< input to first new picture (median over tries)
    double worstMs = -1;    ///< slowest try
    double settleMs = -1;   ///< input (or release) to the last picture
    int pictures = 0;       ///< new pictures shown while a key was held / a drag went on
    int distinct = 0;       ///< ... of which differ from the one before (by time, or by look with VP_SEEK_PIXELS)
    double maxGapMs = -1;   ///< longest wait for a new picture during that
    double landErr = 0;     ///< where it landed minus where it was asked to land (s)
    int tries = 0;
    int timeouts = 0;
    int exactRepeats = 0;   ///< repeats of a held key, in a burst, that asked for an exact seek
    double barErr = 0;      ///< once settled, the largest gap between the bar's time and mpv's (s)
    qint64 t0 = -1;         ///< the first press, or the grab, on the watch's clock (ms)
    qint64 up = -1;         ///< the key or the mouse let go, on the same clock (ms)
};

} // namespace

/// Before a check of what the window showed (PictureWatch::wasCovered()).
#define SKIP_IF_COVERED() \
    do { \
        if (m_watch->wasCovered()) \
            VP_SKIP("another window covered the test's, so what it showed can't be told"); \
    } while (false)

class TestSeek : public QObject
{
    Q_OBJECT
private:
    std::unique_ptr<MainWindow> m_window;
    std::unique_ptr<PictureWatch> m_watch;
    QSlider *m_bar = nullptr;
    QList<Result> m_results;
    bool m_measureOnly = false;
    // The window is the one keys go to, so its menu shortcuts work: made
    // active by the system, or, on a Mac desktop where macOS keeps Terminal
    // in front, in Qt alone (KeysActive.h). Only if neither works (a Mac)
    // do the key tests skip; the mouse tests run on. Everywhere else a
    // window that won't become active fails.
    bool m_active = false;
    QString m_settled;   // what settle() waited for, the last time

    bool openFile(const QString &path)
    {
        m_window = std::make_unique<MainWindow>();
        m_window->player()->setMpvProperty(QStringLiteral("ao"), QStringLiteral("null"));
        for (const QString &kv : qEnvironmentVariable("VP_SEEK_MPV").split(QLatin1Char(' '), Qt::SkipEmptyParts))
            m_window->player()->setMpvProperty(kv.section(QLatin1Char('='), 0, 0), kv.section(QLatin1Char('='), 1));
        // Shorter on Linux CI, at the same width (ShortWindow.h).
        shortwindow::resize(m_window.get(), {960, 600});
        keysactive::prepare(m_window.get());
#ifdef Q_OS_MACOS
        // In front of the other apps' windows: a Mac draws nothing in a
        // window they cover, and these tests look at what is drawn
        // (PictureWatch::wasCovered()).
        m_window->setWindowFlag(Qt::WindowStaysOnTopHint);
#endif
        m_window->show();
        if (!QTest::qWaitForWindowExposed(m_window.get()))
            return false;
        const keysactive::How how = keysactive::activate(m_window.get());
        m_active = how != keysactive::How::None;
        // Asked to take a Mac's way (tst_seek_keys_without_system): it must
        // be that way, or the run shows nothing about it.
        if (keysactive::withoutSystem() && how != keysactive::How::QtOnly)
            return false;
#ifndef Q_OS_MACOS
        if (!m_active)
            return false;
#endif
        auto *video = m_window->findChild<MpvVideoWidget *>();
        if (!QTest::qWaitFor([&] { return video->isReady() || video->hasFailed(); }, 10000) || !video->isReady())
            return false;
        m_watch = std::make_unique<PictureWatch>(m_window.get());
        m_bar = m_window->findChild<QSlider *>(QStringLiteral("SeekSlider"));
        m_window->openFiles({path});
        // A file with no picture (a song) shows none: its seeks count when mpv
        // restarts playback (measuring only).
        if (m_measureOnly) {
            (void)QTest::qWaitFor([&] { return m_window->player()->duration() > 0; }, 10000);
            QTest::qWait(300);
            const bool sound = m_window->player()->getMpvProperty(QStringLiteral("current-tracks/video")).toMap().isEmpty();
            m_watch->setSoundOnly(sound);
            if (sound)
                return QTest::qWaitFor([&] { return m_bar->maximum() > 0; }, 10000);
        }
        const bool ok = m_watch->waitFirstAfter(0, 30000).at >= 0
                        && QTest::qWaitFor([&] { return m_window->player()->duration() > 0 && m_bar->maximum() > 0; }, 10000);
        QTest::qWait(500);
        return ok;
    }

    void closeFile()
    {
        m_watch.reset();
        m_window.reset();
        m_bar = nullptr;
    }

    /// Puts playback at `seconds` (exact) and waits until it plays on.
    void startAt(double seconds)
    {
        m_watch->clear();
        const qint64 t0 = m_watch->now();
        m_window->player()->seek(seconds);
        m_watch->waitFirstAfter(t0, 30000);
        m_watch->waitSettled(400);
        if (m_window->player()->isPaused())
            m_window->player()->play();
        QTest::qWait(300);
        m_watch->clear();
    }

    /// Makes exact seeks slow on any machine: a filter lets mpv decode at
    /// most ten times as fast as the file plays, and every frame from the
    /// keyframe on goes through it (hr-seek-framedrop=no). In
    /// seek_longgop.mp4 (10 pictures a second, a keyframe every 20 s) an
    /// exact seek to 16 s past a keyframe then takes about 1.6 s.
    void slowExactSeeks()
    {
        MpvPlayer *player = m_window->player();
        player->setMpvProperty(QStringLiteral("hr-seek-framedrop"), false);
        player->setMpvProperty(QStringLiteral("vf"), QStringLiteral("lavfi=[realtime=speed=10]"));
        QTest::qWait(300);
    }

    /// Paused at `from` with slow exact seeks, presses `keys` (+5 for Right,
    /// -5 for Left) `gapMs` apart, then checks that the picture, mpv and the
    /// bar all end where the presses add up to.
    void tapsLandExactly(double from, const QList<int> &keys, int gapMs)
    {
        MpvPlayer *player = m_window->player();
        startAt(from);
        player->pause();
        QTRY_VERIFY(player->isPaused());
        slowExactSeeks();
        double want = player->position();
        m_watch->clear();
        int overtaken = 0;
        for (int i = 0; i < keys.size(); ++i) {
            if (i > 0)
                QTest::qWait(gapMs);
            if (player->isSeeking())
                ++overtaken;
            const Qt::Key key = keys[i] > 0 ? Qt::Key_Right : Qt::Key_Left;
            press(key);
            release(key);
            want = std::clamp(want + keys[i], 0.0, player->duration());
        }
        const Picture last = settle(800);
        QVERIFY2(overtaken >= 1, "no press came during a seek, so this test shows nothing");
        QVERIFY(std::abs(player->getMpvProperty(QStringLiteral("time-pos")).toDouble() - want) < 0.15);
        QVERIFY(std::abs(m_bar->value() / 1000.0 - want) < 0.06);
        SKIP_IF_COVERED();
        QVERIFY2(std::abs(last.pos - want) < 0.15, qPrintable(QStringLiteral("landed at %1, not %2").arg(last.pos).arg(want)));
    }

    void press(Qt::Key key, Qt::KeyboardModifiers mods = Qt::NoModifier, bool repeat = false)
    {
        QTest::simulateEvent(m_window.get(), true, key, mods, QString(), repeat);
    }
    void release(Qt::Key key, Qt::KeyboardModifiers mods = Qt::NoModifier)
    {
        QTest::simulateEvent(m_window.get(), false, key, mods, QString(), false);
    }

    static int countDistinct(const QList<Picture> &pictures)
    {
        int n = 0;
        for (qsizetype i = 0; i < pictures.size(); ++i) {
            const Picture &p = pictures[i];
            if (i == 0 || (p.look ? p.look != pictures[i - 1].look : std::abs(p.pos - pictures[i - 1].pos) > 0.01))
                ++n;
        }
        return n;
    }

    /// Once a seek has settled: how far the bar's time is from where mpv
    /// says playback is (s). The time shown beside the bar is the bar's.
    double barGap()
    {
        return std::abs(m_bar->value() / 1000.0 - m_watch->timePos());
    }

    void report(const Result &r)
    {
        m_results.append(r);
        qInfo().noquote() << QStringLiteral("%1 | %2 | first %3 ms | worst %4 ms | settle %5 ms | pictures %6 (%11 new) | max gap %7 ms | landed %8 s off | timeouts %9/%10 | bar off %12 s")
                                 .arg(r.file, -28)
                                 .arg(r.scenario, -18)
                                 .arg(r.firstMs, 0, 'f', 0)
                                 .arg(r.worstMs, 0, 'f', 0)
                                 .arg(r.settleMs, 0, 'f', 0)
                                 .arg(r.pictures)
                                 .arg(r.maxGapMs, 0, 'f', 0)
                                 .arg(r.landErr, 0, 'f', 2)
                                 .arg(r.timeouts)
                                 .arg(r.tries)
                                 .arg(r.distinct)
                                 .arg(r.barErr, 0, 'f', 2);
        const QString out = qEnvironmentVariable("VP_SEEK_REPORT");
        if (!out.isEmpty()) {
            QFile f(out);
            if (f.open(QIODevice::Append)) {
                QJsonObject o{{QStringLiteral("file"), r.file},
                              {QStringLiteral("scenario"), r.scenario},
                              {QStringLiteral("first_ms"), r.firstMs},
                              {QStringLiteral("worst_ms"), r.worstMs},
                              {QStringLiteral("settle_ms"), r.settleMs},
                              {QStringLiteral("pictures"), r.pictures},
                              {QStringLiteral("distinct"), r.distinct},
                              {QStringLiteral("max_gap_ms"), r.maxGapMs},
                              {QStringLiteral("land_err_s"), r.landErr},
                              {QStringLiteral("tries"), r.tries},
                              {QStringLiteral("timeouts"), r.timeouts},
                              {QStringLiteral("bar_err_s"), r.barErr}};
                f.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
            }
        }
    }

    // --- scenarios ---------------------------------------------------------

    /// Single presses of `key`; each lands `step` seconds from where it was.
    Result keyPresses(const QString &name, Qt::Key key, Qt::KeyboardModifiers mods, double step, double from, int tries,
                      bool paused = false)
    {
        Result r{QFileInfo(m_window->player()->currentFile()).fileName(), name};
        QList<double> times, errs;
        startAt(from);
        if (paused) {
            // Paused, the seek's picture is the only one that shows, and
            // where it lands is exact (no playing on meanwhile).
            m_window->player()->pause();
            (void)QTest::qWaitFor([&] { return m_window->player()->isPaused(); }, 5000);
            QTest::qWait(300);
            m_watch->clear();
        }
        for (int i = 0; i < tries; ++i) {
            const double before = m_watch->timePos();
            m_watch->clear();
            const qint64 t0 = m_watch->now();
            press(key, mods);
            release(key, mods);
            if (qEnvironmentVariableIsSet("VP_SEEK_TRACE"))
                qInfo("key at %lld ms, handled by %lld ms [%lld]", t0, m_watch->now(), QDateTime::currentMSecsSinceEpoch() % 100000);
            const Picture p = m_watch->waitFirstAfter(t0);
            ++r.tries;
            if (p.at < 0) {
                ++r.timeouts;
                continue;
            }
            const double ms = p.at - t0;
            times.append(ms);
            // While playing, the clock moves on during the seek: allow for it.
            errs.append(p.pos - (before + step));
            m_watch->waitSettled(400);
            r.barErr = std::max(r.barErr, barGap());
            QTest::qWait(600);
        }
        r.firstMs = median(times);
        r.worstMs = times.isEmpty() ? -1 : *std::max_element(times.begin(), times.end());
        r.landErr = median(errs);
        return r;
    }

    /// Moves the pointer as a hand would: the real one too, which the window
    /// reads to keep its controls up (QTest's own move is an event only, so
    /// the controls faded out and one click in five went to the picture).
    /// Then waits `waitMs`.
    static void moveMouse(QWindow *win, const QPoint &pos, int waitMs = 300)
    {
        QCursor::setPos(win->mapToGlobal(pos));
        QTest::mouseMove(win, pos);
        if (waitMs > 0)
            QTest::qWait(waitMs);
    }

    /// After a burst (a held key, a drag): waits for the exact seek that
    /// ends it (the key's comes 250 ms after the last press) to finish, and
    /// then for the pictures to stop. On a slow file that seek decodes for
    /// seconds without a new picture, so quiet alone doesn't mean done.
    ///
    /// Not just for no seek to run 300 ms on: on a busy machine the
    /// window's 250 ms timer came later than that, the burst's last
    /// keyframe seek was done by then, and the exact seek, sent a moment
    /// later from the keyframe up to 20 s back, took longer than `quietMs`.
    /// The keyframe picture before it was then read as the landing, 15-20 s
    /// short (100 s for 120 s, 80 s for 95.7 s): 22 runs in 128 of the
    /// held-key test beside 15 other copies, six CPU hogs and a build. In
    /// all 22 the seek log shows the exact seek sent, and run by mpv, after
    /// the test had stopped waiting. Until the player has asked for that
    /// exact seek it says the newest seek is a keyframe one
    /// (isKeyframeSeek()).
    Picture settle(int quietMs)
    {
        QTest::qWait(300);
        MpvPlayer *player = m_window->player();
        const qint64 from = m_watch->now();
        const bool done = QTest::qWaitFor([&] { return !player->isKeyframeSeek() && !player->isSeeking(); }, 30000);
        const qint64 seeksDone = m_watch->now();
        const Picture last = m_watch->waitSettled(quietMs);
        m_settled = QStringLiteral("from %1 ms: %2 at %3 ms, then the last picture waited for until %4 ms")
                        .arg(from)
                        .arg(done ? QStringLiteral("the player's seeks done (none running, the last exact)")
                                  : QStringLiteral("the player's seeks NOT done after 30 s"))
                        .arg(seeksDone)
                        .arg(m_watch->now());
        return last;
    }

    /// What the watch and the player saw in `r`, printed before a check of
    /// it fails: the drag test fails now and then on the owner's PC (2
    /// pictures, then none for 1.7 s), and passes alone, with nothing to say
    /// where the chain from seek to picture broke. (The Mac's one failure, a
    /// held key's landing 10.7 s short, was a covered window:
    /// PictureWatch::wasCovered().) Every picture counted, each check's
    /// state, and the player's seek log, all in ms on the watch's clock.
    void tellWhatWasSeen(const Result &r, const SeekPacing &log) const
    {
        QStringList lines;
        lines << QStringLiteral("Seen (ms on the watch's clock; pressed or grabbed at %1, let go at %2):")
                     .arg(r.t0)
                     .arg(r.up);
        for (const Picture &p : m_watch->pictures())
            lines << QStringLiteral("  picture at %1 ms: %2 s (mpv said the seek was done at %3 ms)")
                         .arg(p.at)
                         .arg(p.pos, 0, 'f', 3)
                         .arg(p.restartAt);
        lines << QStringLiteral("  the watch: ") + m_watch->state();
        const MpvPlayer *player = m_window->player();
        lines << QStringLiteral("  the player: %1, the last seek %2; shown %3 s, asked %4 s; the window %5")
                     .arg(player->isSeeking() ? QStringLiteral("seeking") : QStringLiteral("not seeking"))
                     .arg(player->isKeyframeSeek() ? QStringLiteral("a keyframe one") : QStringLiteral("exact"))
                     .arg(player->shownPosition(), 0, 'f', 3)
                     .arg(player->position(), 0, 'f', 3)
                     .arg(m_window->isActiveWindow() ? QStringLiteral("active") : QStringLiteral("not active"));
        lines << QStringLiteral("  settling: ") + m_settled;
        lines << QStringLiteral("  the player's seek log (vp.seek), from the press or grab:");
        for (const QString &line : log.lines(m_watch->startRef(), r.t0))
            lines << QStringLiteral("    ") + line;
        qInfo("%s", qPrintable(lines.join(QLatin1Char('\n'))));
    }

    /// The key held down for `holdMs`, repeating every `repeatMs` as a
    /// keyboard does, then let go.
    /// With `holdPress` > 0, mpv's playback-restarts are held back
    /// (MpvPlayer::holdPlaybackRestartsForTests()) from just before that
    /// press until just after the next: the seek running when that next
    /// press comes shows its picture only then, as on a machine where a
    /// keyframe seek takes longer than a repeat, so that press waits for it
    /// on any machine, idle or busy (SeekPacing has a wait to check).
    Result keyHeld(const QString &name, Qt::Key key, double step, double from, int holdMs,
                   bool paused = false, int repeatMs = 33, int holdPress = 0)
    {
        Result r{QFileInfo(m_window->player()->currentFile()).fileName(), name};
        MpvPlayer *player = m_window->player();
        auto letGo = qScopeGuard([&] { player->holdPlaybackRestartsForTests(false); });
        startAt(from);
        if (paused) {
            // Paused, every press counts from where the last one went, so
            // where it ends is exact (playing, a press after the first seek
            // is done counts from where playback has got to by then).
            m_window->player()->pause();
            (void)QTest::qWaitFor([&] { return m_window->player()->isPaused(); }, 5000);
            QTest::qWait(200);
            m_watch->clear();
        }
        const double before = m_watch->timePos();
        m_watch->clear();
        const qint64 t0 = m_watch->now();
        press(key);
        int presses = 1;
        qint64 lastPress = m_watch->now();
        // A keyboard waits ~500 ms, then repeats every `repeatMs` whether or
        // not the app keeps up: presses it was too busy for arrive late, in
        // a burst, as they would from the system's queue, and all before the
        // key goes up, at `holdMs`. However late this loop runs, the count
        // is the same: 1 + (holdMs - 501) / repeatMs + 1. (Counting by the
        // time of a late pass, a busy machine went to 22-28 presses for 21,
        // the target past the file's end.)
        auto pressDue = [&](qint64 at) {
            const qint64 held = std::min<qint64>(at - t0, holdMs - 1);
            const qint64 due = held < 500 ? 1 : 1 + (held - 500) / repeatMs + 1;
            while (presses < due) {
                const qint64 sinceLast = m_watch->now() - lastPress;
                lastPress = m_watch->now();
                if (presses + 1 == holdPress)
                    player->holdPlaybackRestartsForTests(true);
                press(key, Qt::NoModifier, true);
                ++presses;
                if (presses == holdPress + 1)
                    player->holdPlaybackRestartsForTests(false);
                // A repeat that comes soon after the one before is a burst
                // (the first comes 500 ms after the press, as a single
                // press would; so may one after this machine stalled).
                if (sinceLast < 150 && !player->isKeyframeSeek())
                    ++r.exactRepeats;
            }
        };
        while (m_watch->now() - t0 < holdMs) {
            QTest::qWait(5);
            pressDue(m_watch->now());
        }
        pressDue(t0 + holdMs);
        player->holdPlaybackRestartsForTests(false);
        const qint64 up = m_watch->now();
        r.t0 = t0;
        r.up = up;
        release(key);
        QList<Picture> during;
        for (const Picture &p : m_watch->pictures())
            if (p.at <= up)
                during.append(p);
        r.pictures = during.size();
        r.distinct = countDistinct(during);
        r.firstMs = during.isEmpty() ? -1 : during.first().at - t0;
        qint64 prev = t0, gap = 0;
        for (const Picture &p : during) {
            gap = std::max(gap, p.at - prev);
            prev = p.at;
        }
        r.maxGapMs = std::max(gap, up - prev);
        const Picture last = settle(800);
        r.settleMs = last.at < 0 ? -1 : last.at - up;
        r.barErr = barGap();
        const double dur = m_window->player()->duration();
        const double want = std::clamp(before + presses * step, 0.0, dur);
        // Where the last picture is, against where `presses` steps from the
        // start lead (the file plays on between pictures, which adds a little).
        r.landErr = last.pos - want;
        r.tries = presses;
        return r;
    }

    /// `count` separate presses of `key`, `everyMs` apart: a person tapping
    /// faster than a slow exact seek finishes, but slower than a key repeats.
    Result keyTaps(const QString &name, Qt::Key key, double step, double from, int count, int everyMs)
    {
        Result r{QFileInfo(m_window->player()->currentFile()).fileName(), name};
        startAt(from);
        const double before = m_watch->timePos();
        m_watch->clear();
        const qint64 t0 = m_watch->now();
        for (int i = 0; i < count; ++i) {
            if (i > 0)
                QTest::qWait(std::max<int>(0, int(t0 + i * everyMs - m_watch->now())));
            press(key);
            release(key);
        }
        const qint64 up = m_watch->now();
        QList<Picture> during;
        for (const Picture &p : m_watch->pictures())
            if (p.at <= up)
                during.append(p);
        r.pictures = during.size();
        r.distinct = countDistinct(during);
        const Picture first = m_watch->waitFirstAfter(t0);
        r.firstMs = first.at < 0 ? -1 : first.at - t0;
        qint64 prev = t0, gap = 0;
        for (const Picture &p : during) {
            gap = std::max(gap, p.at - prev);
            prev = p.at;
        }
        r.maxGapMs = std::max(gap, up - prev);
        const Picture last = settle(800);
        r.settleMs = last.at < 0 ? -1 : last.at - up;
        r.barErr = barGap();
        const double dur = m_window->player()->duration();
        r.landErr = last.pos - std::clamp(before + count * step, 0.0, dur);
        r.tries = count;
        return r;
    }

    /// Clicks on the bar beside the handle at each fraction of its length.
    Result barClicks(const QList<double> &fractions)
    {
        Result r{QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("click on bar")};
        QList<double> times, errs;
        startAt(m_window->player()->duration() * 0.05);
        QWindow *win = m_window->windowHandle();
        for (double f : fractions) {
            const int value = int(m_bar->maximum() * f);
            const QPoint at(xFor(m_bar, value), m_bar->height() / 2);
            if (std::abs(at.x() - handleCentre(m_bar).x()) < 20)
                continue;   // on the handle: that grabs it, it doesn't seek
            // The pointer goes to the bar first, as a hand would, which also
            // brings back the controls if they faded.
            const QPoint inWin = m_bar->mapTo(m_window.get(), at);
            moveMouse(win, inWin - QPoint(0, 30), 0);
            moveMouse(win, inWin);
            m_watch->clear();
            const qint64 t0 = m_watch->now();
            QTest::mousePress(win, Qt::LeftButton, {}, inWin);
            const double asked = m_bar->sliderPosition() / 1000.0;
            QTest::mouseRelease(win, Qt::LeftButton, {}, inWin);
            const Picture p = m_watch->waitFirstAfter(t0);
            if (qEnvironmentVariableIsSet("VP_SEEK_TRACE"))
                qInfo("click at %.2f of the bar: asked %.1f s, bar down %d, seeking %d, picture %lld",
                      f, asked, int(m_bar->isSliderDown()), int(m_window->player()->isSeeking()), p.at);
            ++r.tries;
            if (p.at < 0) {
                ++r.timeouts;
                continue;
            }
            times.append(p.at - t0);
            const Picture last = m_watch->waitSettled(500);
            r.barErr = std::max(r.barErr, barGap());
            errs.append(std::abs(last.pos - asked) - (last.at - p.at) / 1000.0);
            QTest::qWait(600);
        }
        r.firstMs = median(times);
        r.worstMs = times.isEmpty() ? -1 : *std::max_element(times.begin(), times.end());
        r.landErr = errs.isEmpty() ? 0 : *std::max_element(errs.begin(), errs.end());
        return r;
    }

    /// Grabs the handle and drags it from `fromF` to `toF` of the bar over
    /// `ms`, with a mouse move every 16 ms, then lets go.
    Result barDrag(double fromF, double toF, int ms)
    {
        Result r{QFileInfo(m_window->player()->currentFile()).fileName(), QStringLiteral("drag bar")};
        startAt(m_window->player()->duration() * fromF);
        QWindow *win = m_window->windowHandle();
        const int y = m_bar->height() / 2;
        const QPoint grab = m_bar->mapTo(m_window.get(), QPoint(handleCentre(m_bar).x(), y));
        const int x1 = xFor(m_bar, int(m_bar->maximum() * toF));
        moveMouse(win, grab - QPoint(0, 30), 0);
        moveMouse(win, grab);
        m_watch->clear();
        const qint64 t0 = m_watch->now();
        QTest::mousePress(win, Qt::LeftButton, {}, grab);
        const int steps = ms / 16;
        for (int i = 1; i <= steps; ++i) {
            const int x = grab.x() + (m_bar->mapTo(m_window.get(), QPoint(x1, y)).x() - grab.x()) * i / steps;
            // The window's own events only: the real pointer, moved too, has
            // no button down, and Windows' word of that ends the drag, as it
            // should (JumpSlider), whenever it comes in between.
            QTest::mouseMove(win, QPoint(x, grab.y()));
            QTest::qWait(16);
        }
        const qint64 up = m_watch->now();
        r.t0 = t0;
        r.up = up;
        if (qEnvironmentVariableIsSet("VP_SEEK_TRACE"))
            qInfo("drag of %d moves took %lld ms", steps, up - t0);
        const double asked = m_bar->sliderPosition() / 1000.0;
        QTest::mouseRelease(win, Qt::LeftButton, {}, QPoint(m_bar->mapTo(m_window.get(), QPoint(x1, y)).x(), grab.y()));
        QList<Picture> during;
        for (const Picture &p : m_watch->pictures())
            if (p.at <= up)
                during.append(p);
        r.pictures = during.size();
        r.distinct = countDistinct(during);
        r.firstMs = during.isEmpty() ? -1 : during.first().at - t0;
        qint64 prev = t0, gap = 0;
        for (const Picture &p : during) {
            gap = std::max(gap, p.at - prev);
            prev = p.at;
        }
        r.maxGapMs = std::max(gap, up - prev);
        const Picture last = settle(800);
        r.settleMs = last.at < 0 ? -1 : last.at - up;
        r.barErr = barGap();
        // The exact seek on release lands on `asked`.
        r.landErr = last.pos - asked;
        r.tries = steps;
        return r;
    }

    void runAll(const QString &path)
    {
        if (!openFile(path)) {
            qWarning("could not open %s", qPrintable(path));
            closeFile();
            return;
        }
        const double dur = m_window->player()->duration();
        const double mid = dur * 0.3;
        // VP_SEEK_ONLY=drag (any part of a scenario's name) runs only those.
        const QString only = qEnvironmentVariable("VP_SEEK_ONLY");
        auto want = [&](const char *name) { return only.isEmpty() || QString::fromUtf8(name).contains(only, Qt::CaseInsensitive); };
        if (want("Right (5 s)"))
            report(keyPresses(QStringLiteral("Right (5 s)"), Qt::Key_Right, {}, 5, mid, 5));
        if (want("Left (5 s)"))
            report(keyPresses(QStringLiteral("Left (5 s)"), Qt::Key_Left, {}, -5, mid + 60, 5));
        if (want("Shift+Right (30 s)"))
            report(keyPresses(QStringLiteral("Shift+Right (30 s)"), Qt::Key_Right, Qt::ShiftModifier, 30, mid, 5));
        if (want("Right paused (5 s)"))
            report(keyPresses(QStringLiteral("Right paused (5 s)"), Qt::Key_Right, {}, 5, mid, 5, true));
        if (want("Left paused (5 s)"))
            report(keyPresses(QStringLiteral("Left paused (5 s)"), Qt::Key_Left, {}, -5, mid + 60, 5, true));
        if (want("Right held 3 s"))
            report(keyHeld(QStringLiteral("Right held 3 s"), Qt::Key_Right, 5, dur * 0.1, 3000));
        if (want("Right held 3 s, paused"))
            report(keyHeld(QStringLiteral("Right held 3 s, paused"), Qt::Key_Right, 5, dur * 0.1, 3000, true));
        if (want("Left held 3 s"))
            report(keyHeld(QStringLiteral("Left held 3 s"), Qt::Key_Left, -5, dur * 0.8, 3000));
        if (want("Right tapped 3/s"))
            report(keyTaps(QStringLiteral("Right tapped 3/s"), Qt::Key_Right, 5, dur * 0.2, 6, 330));
        if (want("click on bar"))
            report(barClicks({0.25, 0.75, 0.4, 0.9, 0.6}));
        if (want("drag bar"))
            report(barDrag(0.1, 0.6, 2000));
        closeFile();
    }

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
        ownsettings::use(QStringLiteral("tst_seek"));
        m_measureOnly = !qEnvironmentVariableIsEmpty("VP_SEEK_FILES");
    }

    // --- the CI test: a small stand-in for big files ------------------------
    // seek_longgop.mp4 has a keyframe only every 20 s, like 4K HEVC from a
    // camera or a streaming service: an exact seek there decodes up to 200
    // frames, while a keyframe seek decodes one. The limits are far from
    // what a fast machine does (docs/seeking.md has the numbers) but far
    // below what a broken seek costs: with each repeat of a held key
    // cancelling the last exact seek, no picture at all shows until the key
    // is let go.

    void init()
    {
        // measure() skips unless measuring: it needs no window first.
        if (m_measureOnly || qstrcmp(QTest::currentTestFunction(), "measure") == 0)
            return;
        QVERIFY(openFile(kData + QStringLiteral("/seek_longgop.mp4")));
    }

    void cleanup() { closeFile(); }

    void heldKeyShowsPicturesThenLandsExactly()
    {
        if (m_measureOnly)
            VP_SKIP("measuring");
        if (!m_active)
            VP_SKIP(kNotActive);
        // Held 1.5 s, repeating 20 times a second once it starts to
        // repeat (500 ms in). Held 1 s at 30 a second, the repeats lasted
        // only 0.5 s, and a busy machine fits two pictures in that: the
        // first press's exact seek (5.7 s to 10.7 s, from the keyframe at
        // 0) took up to 0.46 s, each keyframe seek after it 0.15-0.4 s, and
        // the repeats' target ran past the next keyframe faster than mpv
        // showed one. With 16 copies at once and six CPU hogs on 4 cores,
        // 13 runs in 48 failed so (2 new pictures; the app's seek log shows
        // the third keyframe seek's picture landing just after the key was
        // let go), and 0 in 48 held so, each with 4 new pictures or more.
        // An app whose held key shows no keyframe picture still fails every
        // time (2 pictures: the first press's and the first repeat's, both
        // exact). The repeats still go 5 s each, 21 of them to 110.7 s,
        // inside the 120 s file, so the landing is still exact and not the
        // file's end; one every 50 ms is still a burst to the app
        // (kSeekBurstMs, 200 ms).
        //
        // But a count of pictures can't tell a player that paces its seeks
        // too slowly from a busy machine: one that sent each waiting seek
        // 300 ms after the keyframe picture before it passed 9 runs in 24
        // beside 7 other copies, a build and four CPU hogs, and every run on
        // a machine with little else to do, where no seek waits. So the
        // pacing itself is checked too, from the player's seek
        // log (SeekPacing): every seek that can go goes in the call that
        // handles the key or the picture. The fourth press's picture is held
        // back until the fifth press has come (keyHeld()), so at least that
        // one waits for a keyframe picture on any machine; on a busy one,
        // many do.
        SeekPacing pacing;
        const Result r = keyHeld(QStringLiteral("Right held 1.5 s, paused"), Qt::Key_Right, 5, 5, 1500, true, 50, 4);
        report(r);
        qInfo("pacing: %d seeks sent; %d waited for a keyframe seek's picture and went %lld ms after it at most",
              pacing.sent(), pacing.waited(), pacing.longestWaitMs());
        // What it saw, before a check below fails (not before a skip).
        const bool pacingFails = pacing.sent() < 3 || pacing.waited() < 1 || !pacing.faults().isEmpty();
        const bool picturesFail = r.exactRepeats != 0 || r.distinct < 3 || r.maxGapMs >= 1500
            || std::abs(r.landErr) >= 0.25 || r.settleMs < 0 || r.settleMs >= 3000;
        if (pacingFails || (picturesFail && !m_watch->wasCovered()))
            tellWhatWasSeen(r, pacing);
        QVERIFY2(pacing.sent() >= 3, "the seek log shows no seeks sent: have its words changed (MpvPlayer.cpp, lcSeek)?");
        QVERIFY2(pacing.waited() >= 1,
                 "a repeat that came while a keyframe seek ran didn't wait for its picture (or the seek log's words changed)");
        QVERIFY2(pacing.faults().isEmpty(),
                 qPrintable(QStringLiteral("the player went back to its event loop with a seek it could send held back, after: ")
                            + pacing.faults().join(QStringLiteral("; "))));
        // The Mac's check of 0.5.0 failed here, 10.7 s short, as it does
        // with the window covered as the key goes up: the player has landed,
        // unseen.
        SKIP_IF_COVERED();
        QCOMPARE(r.exactRepeats, 0);   // a held key seeks to keyframes, which show a picture fast
        QVERIFY2(r.distinct >= 3, "the picture must follow a held key");
        QVERIFY2(r.maxGapMs < 1500, "no long freeze while a key is held");
        QVERIFY2(std::abs(r.landErr) < 0.25, "every press counts 5 s, and the last lands exactly");
        QVERIFY(r.settleMs >= 0 && r.settleMs < 3000);
    }

    void singlePressIsExact()
    {
        if (m_measureOnly)
            VP_SKIP("measuring");
        if (!m_active)
            VP_SKIP(kNotActive);
        const Result r = keyPresses(QStringLiteral("Right (5 s)"), Qt::Key_Right, {}, 5, 31, 3);
        report(r);
        SKIP_IF_COVERED();
        QCOMPARE(r.timeouts, 0);
        QVERIFY2(std::abs(r.landErr) < 0.2, "5 s is 5 s");
        QVERIFY2(r.worstMs < 4000, "an exact seek across a 20 s keyframe gap");
    }

    void timeShowsTheTargetAtOnce()
    {
        if (m_measureOnly)
            VP_SKIP("measuring");
        if (!m_active)
            VP_SKIP(kNotActive);
        startAt(31);
        m_window->player()->pause();
        QTRY_VERIFY(m_window->player()->isPaused());
        const double before = m_window->player()->position();
        m_watch->clear();
        press(Qt::Key_Right);
        release(Qt::Key_Right);
        // Before the seek is done, the bar is already where it goes, and
        // stays there: it never jumps back to where the picture was.
        QVERIFY(std::abs(m_bar->value() / 1000.0 - (before + 5)) < 0.05);
        const bool shown = m_watch->waitFirstAfter(0).at >= 0;
        SKIP_IF_COVERED();
        QVERIFY(shown);
        QVERIFY(std::abs(m_bar->value() / 1000.0 - (before + 5)) < 0.05);
    }

    // Presses tapped faster than an exact seek finishes (a 4K film with
    // keyframes far apart) must not each replace the last before it shows
    // anything: the picture then stood still for as long as the taps went
    // on. A press while the last seek still runs goes to a keyframe, which
    // shows at once, and then lands exactly. Slow on any machine: a
    // filter lets mpv decode at most ten times as fast as the file plays,
    // and every frame from the keyframe on goes through it
    // (hr-seek-framedrop=no), so the exact seek from the keyframe at 20 s to
    // 36 s takes about 1.6 s, and the second press comes 0.3 s into it.
    void tapDuringASlowSeekShowsAPicture()
    {
        if (m_measureOnly)
            VP_SKIP("measuring");
        if (!m_active)
            VP_SKIP(kNotActive);
        MpvPlayer *player = m_window->player();
        startAt(31);
        player->pause();
        QTRY_VERIFY(player->isPaused());
        slowExactSeeks();
        const double before = player->position();
        m_watch->clear();
        const qint64 t0 = m_watch->now();
        press(Qt::Key_Right);
        release(Qt::Key_Right);
        QTest::qWait(300);
        QVERIFY2(player->isSeeking() && m_watch->pictures().isEmpty(),
                 "the first press's exact seek must still be running, or this test shows nothing");
        press(Qt::Key_Right);
        release(Qt::Key_Right);
        const Picture last = settle(800);
        const QList<Picture> shown = m_watch->pictures();
        SKIP_IF_COVERED();
        QVERIFY(!shown.isEmpty());
        for (const Picture &p : shown)
            qInfo("picture at %.3f s, %lld ms after the first press", p.pos, p.at - t0);
        // First the keyframe's picture, while the exact seek isn't done:
        // before, the only picture was the last press's exact one.
        QVERIFY2(shown.size() >= 2 && std::abs(shown.first().pos - (before + 10)) > 0.5,
                 "a picture shows before the exact seek lands");
        QVERIFY2(std::abs(last.pos - (before + 10)) < 0.2, "both presses count 5 s, and the last lands exactly");
        QVERIFY(std::abs(m_bar->value() / 1000.0 - (before + 10)) < 0.05);
    }

    // Taps back, and back and forth, during slow seeks: each counts 5 s,
    // and the last lands exactly, as single presses do.
    void tapsBackLandExactly()
    {
        if (m_measureOnly)
            VP_SKIP("measuring");
        if (!m_active)
            VP_SKIP(kNotActive);
        tapsLandExactly(95, {-5, -5, -5, -5, -5, -5}, 330);
    }

    void tapsBothWaysLandExactly()
    {
        if (m_measureOnly)
            VP_SKIP("measuring");
        if (!m_active)
            VP_SKIP(kNotActive);
        tapsLandExactly(50, {5, 5, -5, 5, -5, -5, 5, 5}, 300);
    }

    // A raw MPEG-2 film (.m2v, .m1v: pictures with no container) states no
    // length, and mpv's is how far it has read, a second or so ahead: the
    // bar ended there, and a press of Right was cut to it (in a 30 s film,
    // 1.7 s on instead of 5). Its pictures are counted now: the bar spans
    // all 30 s, and Right and Left go 5 s each, the bar with the picture.
    // 30 s: a 1 s film 30 times over, as films joined end to end.
    void rawMpegVideoKeysSkipFiveSeconds()
    {
        if (m_measureOnly)
            VP_SKIP("measuring");
        closeFile();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile second(kData + QStringLiteral("/mpeg2_160x90_1s.m2v"));
        QVERIFY(second.open(QIODevice::ReadOnly));
        const QString path = dir.filePath(QStringLiteral("film.m2v"));
        {
            QFile film(path);
            QVERIFY(film.open(QIODevice::WriteOnly));
            QVERIFY(film.write(second.readAll().repeated(30)) > 0);
        }
        QVERIFY(openFile(path));
        if (!m_active)
            VP_SKIP(kNotActive);
        // The count of its pictures takes a few ms, more on a busy machine:
        // wait for it, but don't fail here, so the keys show what's wrong.
        (void)QTest::qWaitFor([this] { return std::abs(m_window->player()->duration() - 30.0) < 0.001; }, 5000);
        const Result right = keyPresses(QStringLiteral("Right (5 s), raw MPEG-2"), Qt::Key_Right, {}, 5, 2, 2, true);
        report(right);
        SKIP_IF_COVERED();
        QCOMPARE(right.timeouts, 0);
        QVERIFY2(std::abs(right.landErr) < 0.2, "5 s is 5 s");
        QVERIFY2(right.barErr < 0.3, "the bar shows where the picture is");
        const Result left = keyPresses(QStringLiteral("Left (5 s), raw MPEG-2"), Qt::Key_Left, {}, -5, 25, 2, true);
        report(left);
        SKIP_IF_COVERED();
        QCOMPARE(left.timeouts, 0);
        QVERIFY2(std::abs(left.landErr) < 0.2, "5 s back is 5 s");
        QVERIFY2(left.barErr < 0.3, "the bar shows where the picture is");
        QVERIFY2(std::abs(m_window->player()->duration() - 30.0) < 0.001,
                 qPrintable(QString::number(m_window->player()->duration())));
        QCOMPARE(m_bar->maximum(), 30000);
    }

    // Two quick taps leave an exact seek waiting behind a keyframe seek's
    // picture (tapDuringASlowSeekShowsAPicture). Next pressed before that
    // picture is read must start the next file at its start: the waiting
    // seek was the last file's. It went into the next file, which started
    // at 42 s, whenever the keyframe seek's playback-restart was read after
    // Next (one try in eight on a 4K AV1 file); here the restart is held
    // back until just after Next (MpvPlayer's test hook), every time.
    void nextRightAfterQuickTapsStartsAtTheStart()
    {
        if (m_measureOnly)
            VP_SKIP("measuring");
        if (!m_active)
            VP_SKIP(kNotActive);
        MpvPlayer *player = m_window->player();
        m_window->addFiles({kData + QStringLiteral("/seek_longgop.mp4")});
        QTest::qWait(300);
        startAt(31);
        player->pause();
        QTRY_VERIFY(player->isPaused());
        slowExactSeeks();
        press(Qt::Key_Right);
        release(Qt::Key_Right);
        QTest::qWait(300);
        QVERIFY2(player->isSeeking(), "the first tap's exact seek must still be running, or this test shows nothing");
        player->holdPlaybackRestartsForTests(true);
        auto unhold = qScopeGuard([&] { player->holdPlaybackRestartsForTests(false); });
        press(Qt::Key_Right);
        release(Qt::Key_Right);
        QTest::qWait(300);   // the keyframe seek is taken and done; its restart waits
        QVERIFY(player->isSeeking());
        m_window->playNext();
        // mpv is opening the next file (this thread reads none of its
        // reports meanwhile, so the next file's start isn't read yet), and
        // only then is the keyframe seek's restart read. Without the wait,
        // mpv would refuse a seek sent into the gap between files.
        QThread::msleep(100);
        unhold.dismiss();
        player->holdPlaybackRestartsForTests(false);
        QTRY_VERIFY_WITH_TIMEOUT(!player->isStarting() && player->duration() > 0 && !player->isIdle(), 10000);
        // Long enough for a stray exact seek to land (about 0.5 s).
        QTest::qWait(1500);
        const double at = player->getMpvProperty(QStringLiteral("time-pos")).toDouble();
        qInfo("the next file is at %.3f s", at);
        QVERIFY2(at < 3.0, qPrintable(QStringLiteral("the next file started at %1 s, not at its start").arg(at)));
        QVERIFY(m_bar->value() / 1000.0 < 3.0);
    }

    void dragShowsPicturesThenLandsExactly()
    {
        if (m_measureOnly)
            VP_SKIP("measuring");
        // The player's seek log, kept for a failure: its pacing isn't
        // checked here.
        SeekPacing log;
        const Result r = barDrag(0.1, 0.7, 1500);
        report(r);
        SKIP_IF_COVERED();
        if (r.distinct < 3 || std::abs(r.landErr) >= 0.25)
            tellWhatWasSeen(r, log);
        QVERIFY2(r.distinct >= 3, "the picture must follow the handle");
        QVERIFY2(std::abs(r.landErr) < 0.25, "letting go lands where the handle is");
    }

    void clickSeeksOnce()
    {
        if (m_measureOnly)
            VP_SKIP("measuring");
        startAt(5);
        m_watch->clear();
        QWindow *win = m_window->windowHandle();
        const QPoint at = m_bar->mapTo(m_window.get(), QPoint(xFor(m_bar, m_bar->maximum() * 6 / 10), m_bar->height() / 2));
        moveMouse(win, at - QPoint(0, 30), 0);
        moveMouse(win, at);
        m_watch->clear();
        QTest::mousePress(win, Qt::LeftButton, {}, at);
        const double asked = m_bar->sliderPosition() / 1000.0;
        QTest::mouseRelease(win, Qt::LeftButton, {}, at);
        const Picture last = settle(800);
        SKIP_IF_COVERED();
        QVERIFY(last.at >= 0);
        QCOMPARE(m_watch->restarts(), 1);   // one exact seek, not one per press and release
        QVERIFY(std::abs(last.pos - asked) < 0.2);
    }

    void measure()
    {
        // A tool, not a test: with nothing to measure it does nothing (no
        // skip, so a run's list of tests that didn't run names only tests).
        if (!m_measureOnly)
            return;
        for (const QString &path : qEnvironmentVariable("VP_SEEK_FILES").split(QLatin1Char(','), Qt::SkipEmptyParts))
            runAll(path);
    }
};

QTEST_MAIN(TestSeek)
#include "tst_seek.moc"
