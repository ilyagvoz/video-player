#pragma once

#include <QAbstractListModel>
#include <QColor>
#include <QIcon>
#include <QList>
#include <QStringList>

/// Ordered list of files to play, and which one is current.
///
/// It is also the model of the playlist panel: one row per file, showing the
/// file name; the current row is bold, in the accent colour, with the
/// "now playing" icon (the stylesheet can't tell which row plays).
///
/// The current entry is tracked by position, not by name, so the same file
/// may appear twice. Moving and removing rows keep the current entry where
/// it is; removing the current entry itself is reported by currentRemoved().
class Playlist : public QAbstractListModel
{
    Q_OBJECT
public:
    enum Role { PathRole = Qt::UserRole + 1, IsCurrentRole };

    explicit Playlist(QObject *parent = nullptr);

    /// Replaces the list; the first entry becomes current.
    void setFiles(const QStringList &files);
    /// Adds to the end; if the list was empty the first added becomes current.
    void append(const QStringList &files);
    /// Inserts before `row` (clamped; -1 or past the end means at the end);
    /// returns the row of the first inserted file. If the list was empty the
    /// first inserted becomes current.
    int insert(int row, const QStringList &files);
    /// Removes the given rows (any order, duplicates and bad rows ignored).
    /// If the current entry is among them, the entry that followed it becomes
    /// current (none, -1, if nothing followed) and currentRemoved() is sent.
    void remove(const QList<int> &rows);
    /// Moves the given rows, in their present order, to just before
    /// `destination` (a row number of the list as it is now; count() means
    /// the end). Returns the new row of the first moved entry, or -1 if
    /// nothing moved.
    int move(const QList<int> &rows, int destination);
    void clear();

    QStringList files() const { return m_files; }
    int count() const { return int(m_files.size()); }
    bool isEmpty() const { return m_files.isEmpty(); }
    QString fileAt(int row) const;

    /// -1 when there is no current entry.
    int currentIndex() const { return m_current; }
    /// Empty string when there is no current entry.
    QString current() const;
    bool setCurrentIndex(int index);

    bool hasNext() const { return m_current >= 0 && m_current + 1 < count(); }
    bool hasPrevious() const { return m_current > 0; }
    /// Moves to the next entry; false (and no change) at the end.
    bool next();
    /// Moves to the previous entry; false (and no change) at the start.
    bool previous();

    /// Look of the current row (set by the UI; the model has no resources).
    void setCurrentStyle(const QIcon &icon, const QColor &color);
    /// Icon for the other rows: a transparent one of the same size keeps the
    /// names lined up.
    void setOtherIcon(const QIcon &icon);

    // QAbstractItemModel
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    Qt::DropActions supportedDropActions() const override;
    Qt::DropActions supportedDragActions() const override;
    QStringList mimeTypes() const override;
    QMimeData *mimeData(const QModelIndexList &indexes) const override;

    /// MIME type of a drag of rows inside the panel (row numbers as text).
    static QString rowsMimeType();
    /// The rows a drag of mimeData() carries, as they are now: rows added
    /// or removed above them during the drag (a folder still being read)
    /// don't shift them. Sorted; empty if none.
    QList<int> draggedRows(const QMimeData *mime) const;

signals:
    void filesChanged();
    void currentIndexChanged(int index);
    /// The current entry was removed from the list (see remove()).
    void currentRemoved();
    /// move() is about to move these rows (sorted, as they are now).
    void rowsAboutToMove(const QList<int> &rows);

private:
    void changeCurrent(int index);
    void emitRowChanged(int row);

    QStringList m_files;
    int m_current = -1;
    QIcon m_currentIcon;
    QIcon m_otherIcon;
    QColor m_currentColor;
};
