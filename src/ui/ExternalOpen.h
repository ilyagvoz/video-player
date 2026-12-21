#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QStringList>
#include <QTimer>

#include <functional>

class MainWindow;

/// Files handed to the app from outside the window, played as people expect:
///  - at launch (the command line, a double-click in Explorer, "Open with");
///  - by a later start of the app, through SingleInstance: the running window
///    plays them, and comes to the front;
///  - on macOS by Finder ("Open With", a double-click, a drop on the Dock
///    icon), as one QFileOpenEvent per file (install this as an event filter
///    on the application); the window comes to the front, out of the Dock.
///    A folder dropped on the Dock icon comes the same way (Info.plist
///    declares folders, at rank None) and opens as Open Folder does: its
///    media files in natural order, read in the background.
///
/// What arrives within a moment forms one batch: Explorer starts the app
/// once per selected file, and Finder sends one event per file. A batch of
/// several items is put in the same fixed order as a drop (loose files,
/// then folders, each by name), whether they came as several messages, in
/// no particular order, or as one command line: Explorer starts the app
/// once with all the files dropped on its shortcut or program file, the
/// grabbed one first, so a season dragged by episode 5 would start there.
/// A typed command line of several items is sorted too; one item plays as
/// given.
///
/// The moment is counted from the app's start for the files the app was
/// started with (addAtStart(): a double-click, "Open with", and on macOS
/// Finder's files at launch): the other starts that Explorer makes for a
/// selection begin with this one, and hand their files over while it still
/// builds its window. So a file double-clicked alone isn't held for the
/// whole moment after the window is up (0.3 s, half the time to its first
/// picture), only for kSettleMs once the window can take others' files
/// (docs/startup-time.md). Files from another start still wait the whole
/// moment after the last of them, as other selected files may follow.
///
/// The wait costs a double-clicked file almost nothing: its start's own
/// file, alone, is asked of mpv at once (MainWindow::openAheadFromOutside(),
/// MpvPlayer::preload()), out of sight and paused, and its first picture is
/// decoded while the batch waits. If the batch is that file, it plays as
/// mpv has it; if other selected files came, the list's first plays, and
/// nothing of the file opened ahead ever shows or sounds. So is the first
/// file a later start hands over, or Finder sends, to a window that is open
/// and empty (started with nothing, or its list cleared). A window with a
/// list keeps it as it is, playing or not, while the batch waits.
///
/// A batch also stays open past its moment while another start's files are
/// still on their way (setHandOffsUnderWay(): SingleInstance has read them
/// but the window hasn't got them yet), up to kHandOffWaitMs. Handing them
/// over needs the window's thread twice (SingleInstance), and a window that
/// is busy for a moment, as on a loaded PC, would otherwise end the batch
/// first: of the files opened together, the first would play and those
/// still on their way would cut in as a second batch, a moment later.
///
/// Into an empty window the batch becomes the playlist. Into a window that
/// already has one it plays at once, as "Play now" does: right after the
/// current file, the rest of the list staying.
class ExternalOpen : public QObject
{
    Q_OBJECT
public:
    explicit ExternalOpen(MainWindow *window, int batchMs = 300);

    /// The least a batch waits for the files of other starts once the
    /// window takes them: their starts, made with this one, are handed
    /// over by then (SingleInstance answers them while the window is built).
    static constexpr int kSettleMs = 100;

    /// One message: the files of one start, or of one QFileOpenEvent.
    void add(const QStringList &files);
    /// The app's own files, given at its start (its command line), with the
    /// time since main() began: they wait for their batch only until
    /// `batchMs` after the start, and at least kSettleMs from now.
    void addAtStart(const QStringList &files, qint64 sinceStartMs);
    /// The time since main() began, for the files Finder sends at launch
    /// (macOS: QFileOpenEvent): those that come before the first batch is
    /// opened, within kStartPhaseMs of the start, count as given at the
    /// start (addAtStart()).
    void setStartClock(const QElapsedTimer &sinceStart) { m_sinceStart = sinceStart; }
    static constexpr int kStartPhaseMs = 10000;

    /// Whether another start's files are on their way to the window
    /// (SingleInstance::handOffsUnderWay()). Unset: never.
    void setHandOffsUnderWay(std::function<bool()> underWay) { m_handOffsUnderWay = std::move(underWay); }
    /// The most a batch waits past its moment for files on their way: a
    /// start that is that slow to finish handing over is stuck or gone. A
    /// start gives up after 5 s (SingleInstance::start()); this is less, so a
    /// stuck one holds the batch less.
    static constexpr int kHandOffWaitMs = 2000;

    /// How long the batch still waits, in ms (-1: none waits). For tests.
    int remainingMs() const { return m_timer.isActive() ? m_timer.remainingTime() : -1; }
    /// add(), and brings the window to the front (a later start of the app:
    /// the person just asked for it, even with no files).
    void addFromOtherStart(const QStringList &files);

    /// macOS, launched with no files of its own: the window isn't shown
    /// until Finder's files come (they come once the app has finished
    /// launching), so it opens at the first video's size
    /// (MainWindow::showForFile()), not at the last one's, to jump to the
    /// new size, black, a moment later. Launched plainly (the Dock), or if
    /// no file comes within kHoldWindowMs, it shows as it was.
    void holdWindowForFinder();
    static constexpr int kHoldWindowMs = 600;
    /// True while files wait for the rest of their batch.
    bool hasPending() const { return m_timer.isActive(); }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    /// How often a batch held for files on their way looks again.
    static constexpr int kHandOffLookMs = 20;

    void flush();
    void waitAtLeast(int ms);
    /// Shows the window held by holdWindowForFinder(), for `firstFile`.
    void showHeldWindow(const QString &firstFile);

    MainWindow *m_window;
    QList<QStringList> m_messages;
    QTimer m_timer;
    int m_batchMs;
    QElapsedTimer m_sinceStart;   // since main() began (invalid: unknown)
    bool m_opened = false;        // a batch was opened
    bool m_holdingWindow = false; // holdWindowForFinder()
    std::function<bool()> m_handOffsUnderWay;
    QElapsedTimer m_heldForHandOffs; // since the batch's moment ended with files on their way
};
