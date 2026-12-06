#pragma once

#include <QWidget>

/// Shown over a loaded video while files are dragged over the window: two
/// halves, "Play now" on the left and "Add to playlist" on the right, the
/// one under the pointer lit. It takes no mouse or drag events itself; the
/// window tells it where the pointer is and asks which half it is over.
class DropZone : public QWidget
{
    Q_OBJECT
public:
    enum class Choice { PlayNow, AddToPlaylist };
    Q_ENUM(Choice)

    explicit DropZone(QWidget *parent = nullptr);

    /// The half at `pos` (this widget's coordinates).
    Choice choiceAt(const QPoint &pos) const;
    /// Lights the half at `pos`.
    void setPointer(const QPoint &pos);
    Choice highlighted() const { return m_choice; }

    /// Where each half is drawn (this widget's coordinates).
    QRect halfRect(Choice choice) const;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    Choice m_choice = Choice::AddToPlaylist;
};
