#pragma once

#include <QWidget>

class QLabel;
class QProgressBar;
class QPushButton;

/// What the window shows where there is no picture (docs/design.md, 5 and 6):
/// with nothing loaded, an invitation to drop or open files; for an audio
/// file, its name. It covers the video area and lets drops through to the
/// window.
class EmptyState : public QWidget
{
    Q_OBJECT
public:
    explicit EmptyState(QWidget *parent = nullptr);

    /// The Open buttons in the order Tab walks them.
    QList<QWidget *> tabOrder() const;

    /// Nothing loaded: the drop hint and the two Open buttons.
    void showWelcome();
    /// An audio file (or video that can't be shown) is playing: its name.
    void showNowPlaying(const QString &title, const QString &detail);
    /// Nothing plays, but the list has files: what happened (`title`), and
    /// what to do (`detail`). The Open buttons show only if `openButtons`.
    void showStoppedList(const QString &title, const QString &detail, bool openButtons);
    /// A file is being fetched (from iCloud, say) before it can play: which
    /// (`title`), how it goes (`detail`), and a bar, `fraction` of it full
    /// (0 to 1; below 0: not known, the bar just moves).
    void showFetching(const QString &title, const QString &detail, double fraction);
    /// Highlights the area while files are dragged over the window.
    void setDragHighlight(bool on);

signals:
    void openFilesClicked();
    void openFolderClicked();

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QLabel *m_icon;
    QLabel *m_title;
    QLabel *m_text;
    QProgressBar *m_progress;
    QPushButton *m_openFiles;
    QPushButton *m_openFolder;
    bool m_dragHighlight = false;
};
