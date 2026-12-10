#include "ExternalOpen.h"

#include "player/StartupTrace.h"
#include "ui/MainWindow.h"

#include <QFileOpenEvent>

#include <utility>

ExternalOpen::ExternalOpen(MainWindow *window, int batchMs)
    : QObject(window)
    , m_window(window)
{
    m_timer.setSingleShot(true);
    m_timer.setInterval(batchMs);
    connect(&m_timer, &QTimer::timeout, this, &ExternalOpen::flush);
}

void ExternalOpen::add(const QStringList &files)
{
    if (files.isEmpty())
        return;
    m_messages.append(files);
    startuptrace::mark("files from outside wait for the rest of their batch");
    m_timer.start();   // restarts: the batch ends a moment after its last file
    m_window->setFilesOnTheWay(true);
}

void ExternalOpen::addFromOtherStart(const QStringList &files)
{
    m_window->bringToFront();
    add(files);
}

bool ExternalOpen::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::FileOpen) {
        auto *open = static_cast<QFileOpenEvent *>(event);
        // macOS brings the app forward, but leaves a window in the Dock
        // there: the file would play unseen.
        m_window->bringToFront();
        add({open->file().isEmpty() ? open->url().toString() : open->file()});
        return true;
    }
    return QObject::eventFilter(watched, event);
}

void ExternalOpen::flush()
{
    const QList<QStringList> messages = std::exchange(m_messages, {});
    if (messages.isEmpty())
        return;
    startuptrace::mark("batch complete");
    if (messages.size() == 1) {
        m_window->openFromOutside(messages.first(), FolderScan::Order::AsGiven);
    } else {
        QStringList files;
        for (const QStringList &message : messages)
            files += message;
        m_window->openFromOutside(files, FolderScan::Order::AsDrop);
    }
    // After: by now the first file is asked for, or the window says why
    // nothing plays, or (a folder being read, a video surface not ready) it
    // keeps black until one of the two; so the invitation to open files
    // doesn't flash back.
    m_window->setFilesOnTheWay(false);
}
