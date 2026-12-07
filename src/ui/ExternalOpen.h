#pragma once

#include <QObject>
#include <QStringList>
#include <QTimer>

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
/// once per selected file, and Finder sends one event per file. A batch
/// that came as one message keeps its order (the command line's); several
/// messages are put in the same fixed order as a drop (loose files, then
/// folders, each by name), as they arrive in no particular order.
///
/// Into an empty window the batch becomes the playlist. Into a window that
/// already has one it plays at once, as "Play now" does: right after the
/// current file, the rest of the list staying.
class ExternalOpen : public QObject
{
    Q_OBJECT
public:
    explicit ExternalOpen(MainWindow *window, int batchMs = 300);

    /// One message: the files of one start, or of one QFileOpenEvent.
    void add(const QStringList &files);
    /// add(), and brings the window to the front (a later start of the app:
    /// the person just asked for it, even with no files).
    void addFromOtherStart(const QStringList &files);

    /// True while files wait for the rest of their batch.
    bool hasPending() const { return m_timer.isActive(); }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void flush();

    MainWindow *m_window;
    QList<QStringList> m_messages;
    QTimer m_timer;
};
