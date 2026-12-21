#include "ExternalOpen.h"

#include "player/StartupTrace.h"
#include "ui/LaunchKind.h"
#include "ui/MainWindow.h"

#include <QFileOpenEvent>

#include <algorithm>
#include <utility>

ExternalOpen::ExternalOpen(MainWindow *window, int batchMs)
    : QObject(window)
    , m_window(window)
    , m_batchMs(batchMs)
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &ExternalOpen::flush);
}

void ExternalOpen::add(const QStringList &files)
{
    if (files.isEmpty())
        return;
    // One file, the first of its batch (a double-click while the app is
    // open): into an empty window mpv opens it now, out of sight, while the
    // batch waits, as it does a start's own file (addAtStart()). A window
    // with a list keeps it as it is meanwhile, playing or not
    // (openAheadFromOutside() opens nothing there).
    if (m_messages.isEmpty() && files.size() == 1)
        m_window->openAheadFromOutside(files.first());
    m_messages.append(files);
    // Restarts: the batch ends a moment after its last file.
    m_timer.start(m_batchMs);
    m_heldForHandOffs.invalidate();
    startuptrace::mark("files from outside wait for the rest of their batch",
                       QString::number(m_batchMs) + QStringLiteral(" ms"));
    m_window->setFilesOnTheWay(true);
}

void ExternalOpen::addAtStart(const QStringList &files, qint64 sinceStartMs)
{
    if (files.isEmpty())
        return;
    m_messages.append(files);
    // One file, the first of the batch (a double-click): most likely the
    // one played. mpv opens it now, out of sight, while the batch waits.
    if (!m_opened && m_messages.size() == 1 && files.size() == 1)
        m_window->openAheadFromOutside(files.first());
    const qint64 left = std::clamp<qint64>(m_batchMs - sinceStartMs, kSettleMs, m_batchMs);
    waitAtLeast(int(left));
    startuptrace::mark("files from outside wait for the rest of their batch",
                       QString::number(m_timer.remainingTime()) + QStringLiteral(" ms"));
    m_window->setFilesOnTheWay(true);
}

void ExternalOpen::waitAtLeast(int ms)
{
    // Never shortens a wait under way: files from another start keep theirs.
    if (!m_timer.isActive() || m_timer.remainingTime() < ms)
        m_timer.start(ms);
}

void ExternalOpen::addFromOtherStart(const QStringList &files)
{
    m_window->bringToFront();
    add(files);
}

void ExternalOpen::holdWindowForFinder()
{
    m_holdingWindow = true;
    startuptrace::mark("window held for the files Finder may send");
    launchkind::whenLaunched(this, [this](bool toOpenFiles) {
        if (!toOpenFiles)
            showHeldWindow({});   // the Dock: no file comes
    });
    QTimer::singleShot(kHoldWindowMs, this, [this] { showHeldWindow({}); });
}

void ExternalOpen::showHeldWindow(const QString &firstFile)
{
    if (!m_holdingWindow)
        return;
    m_holdingWindow = false;
    if (firstFile.isEmpty())
        m_window->showRestored();
    else
        m_window->showForFile(firstFile);
    startuptrace::mark("window shown");
}

bool ExternalOpen::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::FileOpen) {
        auto *open = static_cast<QFileOpenEvent *>(event);
        showHeldWindow(open->file());
        // macOS brings the app forward, but leaves a window in the Dock
        // there: the file would play unseen.
        m_window->bringToFront();
        const QString file = open->file().isEmpty() ? open->url().toString() : open->file();
        // Finder's files at launch come as these events, once the window
        // is up: as given at the start, as a command line's are.
        if (!m_opened && m_sinceStart.isValid() && m_sinceStart.elapsed() < kStartPhaseMs)
            addAtStart({file}, m_sinceStart.elapsed());
        else
            add({file});
        return true;
    }
    return QObject::eventFilter(watched, event);
}

void ExternalOpen::flush()
{
    if (m_messages.isEmpty())
        return;
    // Another start's files are on their way: they belong to this batch
    // (ExternalOpen.h). Looked at again shortly; their arrival (add())
    // gives the batch its whole moment again.
    if (m_handOffsUnderWay && m_handOffsUnderWay()) {
        if (!m_heldForHandOffs.isValid())
            m_heldForHandOffs.start();
        if (m_heldForHandOffs.elapsed() < kHandOffWaitMs) {
            m_timer.start(kHandOffLookMs);
            return;
        }
    }
    m_heldForHandOffs.invalidate();
    const QList<QStringList> messages = std::exchange(m_messages, {});
    m_opened = true;
    startuptrace::mark("batch complete");
    QStringList files;
    for (const QStringList &message : messages)
        files += message;
    // Several items, from one start or many, in the fixed order of a drop:
    // Explorer starts the app once with all the files dropped on its
    // shortcut, the grabbed one first (ExternalOpen.h). One item as given.
    m_window->openFromOutside(files, files.size() > 1 ? FolderScan::Order::AsDrop : FolderScan::Order::AsGiven);
    // Played by now if it was the batch's first file; else gone unseen.
    m_window->endOpenAhead();
    // After: by now the first file is asked for, or the window says why
    // nothing plays, or (a folder being read, a video surface not ready) it
    // keeps black until one of the two; so the invitation to open files
    // doesn't flash back.
    m_window->setFilesOnTheWay(false);
}
