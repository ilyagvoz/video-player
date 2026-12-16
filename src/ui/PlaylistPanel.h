#pragma once

#include <QKeySequence>
#include <QListView>
#include <QWidget>

class Playlist;
class QLabel;
class QToolButton;

/// The list inside the playlist panel.
///
/// Rows are dragged to reorder them; files and folders dragged in from
/// outside are inserted where they are dropped. The view does both itself
/// (rather than through QAbstractItemView's model-based drag and drop, which
/// would delete the dragged rows after a move).
class PlaylistView : public QListView
{
    Q_OBJECT
public:
    explicit PlaylistView(QWidget *parent = nullptr);

    QList<int> selectedRows() const;
    /// The list's own keys, for the Keyboard Shortcuts list: what each
    /// does, and its keys. The same table drives the keys themselves.
    struct KeyHelp
    {
        QString what;
        QList<QKeySequence> keys;
    };
    static QList<KeyHelp> keyHelp();
    /// Row a drop at `pos` (viewport coordinates) inserts before.
    int dropRow(const QPoint &pos) const;

signals:
    void playRequested(int row);
    void removeRequested(const QList<int> &rows);
    /// Local files or folders dropped from outside, to insert before `row`.
    void pathsDropped(const QStringList &paths, int row);
    /// After pathsDropped(), when the drag came from another app.
    void droppedFromAnotherApp();

protected:
    bool event(QEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void startDrag(Qt::DropActions supportedActions) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    bool acceptable(const QMimeData *mime) const;
    bool m_tabbedInto = false;   // Tab brought the keyboard here, not a click
    /// Moves the chosen rows one place up (-1) or down (1).
    void moveSelected(int by);
};

/// The playlist, overlaid on the right edge of the video (docs/design.md, 4).
/// It doesn't hide by itself: the user opened it, the user closes it.
class PlaylistPanel : public QWidget
{
    Q_OBJECT
public:
    explicit PlaylistPanel(Playlist *playlist, QWidget *parent = nullptr);

    PlaylistView *view() const { return m_view; }
    /// The panel's controls in the order Tab walks them.
    QList<QWidget *> tabOrder() const;
    /// Scrolls so the current entry can be seen.
    void revealCurrent();

signals:
    void playRequested(int row);
    void addRequested();
    void addFolderRequested();
    void clearRequested();
    void closeRequested();
    void removeRequested(const QList<int> &rows);
    void pathsDropped(const QStringList &paths, int row);
    /// After pathsDropped(), when the drag came from another app (a file
    /// manager): the window then takes the keyboard.
    void droppedFromAnotherApp();

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    void updateCount();

    Playlist *m_playlist;
    PlaylistView *m_view;
    QLabel *m_count;
    QLabel *m_hint;
    QToolButton *m_add = nullptr;
    QToolButton *m_addFolder = nullptr;
    QToolButton *m_clear = nullptr;
    QToolButton *m_close = nullptr;
};
