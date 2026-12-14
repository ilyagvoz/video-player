#pragma once

#include <QWidget>

/// Shown over a loaded video while files are dragged over the window: two
/// halves, "Play now" on the left and "Add to playlist" on the right, the
/// one under the pointer lit. It takes no mouse or drag events itself; the
/// window tells it where the pointer is and asks which half it is over.
///
/// Once the list has finished (the last file held on its last frame) there
/// is nothing to choose: one panel, "Play", lit all over (setSingle()).
class DropZone : public QWidget
{
    Q_OBJECT
public:
    enum class Choice { PlayNow, AddToPlaylist, Play };
    Q_ENUM(Choice)

    explicit DropZone(QWidget *parent = nullptr);

    /// One panel ("Play") instead of the two halves.
    void setSingle(bool single);
    bool isSingle() const { return m_single; }
    /// The list keeps itself in size order (MainWindow::sortsBySize()):
    /// what is added goes in by its size, not after the rest, and "Add to
    /// playlist" says so.
    void setSortsBySize(bool on);

    /// The words under a choice's title, as drawn.
    QString hint(Choice choice) const;

    /// The half at `pos` (this widget's coordinates); Play when single.
    Choice choiceAt(const QPoint &pos) const;
    /// Lights the half at `pos`.
    void setPointer(const QPoint &pos);
    Choice highlighted() const { return m_choice; }

    /// Where each half (or the single panel) is drawn (this widget's
    /// coordinates).
    QRect halfRect(Choice choice) const;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    Choice m_choice = Choice::AddToPlaylist;
    bool m_single = false;
    bool m_sortsBySize = false;
};
