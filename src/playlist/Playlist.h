#pragma once

#include <QAbstractListModel>
#include <QColor>
#include <QHash>
#include <QIcon>
#include <QList>
#include <QStringList>

#include <vector>

/// Ordered list of files to play, and which one is current.
///
/// It is also the model of the playlist panel: one row per file, showing the
/// file name and its size, if known (SizeTextRole, "1.46 GB"); the current row is bold, in the accent colour, with the
/// "now playing" icon (the stylesheet can't tell which row plays). A file
/// that could not be played is marked too: dimmed, with a warning icon and
/// the reason in its tooltip, until it plays.
///
/// The current entry is tracked by position, not by name, so the same file
/// may appear twice. Moving and removing rows keep the current entry where
/// it is; removing the current entry itself is reported by currentRemoved().
class Playlist : public QAbstractListModel
{
    Q_OBJECT
public:
    enum Role { PathRole = Qt::UserRole + 1, IsCurrentRole, SizeTextRole };

    explicit Playlist(QObject *parent = nullptr);

    /// Replaces the list; the first entry becomes current.
    void setFiles(const QStringList &files);
    /// Adds to the end; if the list was empty the first added becomes current.
    /// `toSort`: as insert().
    void append(const QStringList &files, bool toSort = false);
    /// Inserts before `row` (clamped; -1 or past the end means at the end);
    /// returns the row of the first inserted file. If the list was empty the
    /// first inserted becomes current. `toSort`: they are put in their place
    /// by the next sortBySize(); otherwise they count as listed where they
    /// are put (dropped on a row, brought back by Undo).
    int insert(int row, const QStringList &files, bool toSort = false);
    /// Removes the given rows (any order, duplicates and bad rows ignored).
    /// If the current entry is among them, the entry that followed it becomes
    /// current (none, -1, if nothing followed) and currentRemoved() is sent.
    void remove(const QList<int> &rows);
    /// Moves the given rows, in their present order, to just before
    /// `destination` (a row number of the list as it is now; count() means
    /// the end). Returns the new row of the first moved entry, or -1 if
    /// nothing moved. Moved rows count as listed where they are put
    /// (sortBySize() leaves them there).
    int move(const QList<int> &rows, int destination);
    /// Puts the files added to be sorted in (insert() or append() with
    /// `toSort`) in their place among the files still to come, after the
    /// current entry: from the biggest to the smallest, by
    /// media::knownSize() (unknown ones last), each before the first listed
    /// file still to come that it sorts before; among files of the same
    /// size by media::sameSizeCompare() (a file dropped on a list in name
    /// order takes its place by name, "Ep 1" before "Ep 2" and "Ep 10").
    /// Nothing else moves: not the rows up to the current entry (played,
    /// or playing), which plays on, nor the order of the listed files
    /// still to come, the list's own or one made by hand (rows moved,
    /// files dropped on a row). A file added above the current entry goes
    /// among those to come. With no current entry, all are to come.
    void sortBySize();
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
    /// Look of a file that could not be played (set by the UI).
    void setFailedStyle(const QIcon &icon, const QColor &color);

    /// Marks every entry of `path` as one that could not be played, with
    /// `reason` (plain words) in its tooltip. Kept by path, so the mark
    /// follows the file when rows move, and comes back if it is added again.
    void setFailed(const QString &path, const QString &reason);
    /// The same for many files at once (a run of files that are gone), with
    /// one change report for the rows they span.
    void setFailed(const QStringList &paths, const QString &reason);
    /// Takes the mark away (the file played after all).
    void clearFailed(const QString &path);
    /// Why `path` could not be played; empty if it is not marked.
    QString failureOf(const QString &path) const { return m_failed.value(path); }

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
    /// `order`: the new order, as old row numbers.
    void reorder(const std::vector<int> &order);
    void changeCurrent(int index);
    /// The current row has played, or plays: it counts as listed from now
    /// on, so sortBySize() never moves it among the files to come.
    void currentPlays();
    void emitRowChanged(int row);

    QStringList m_files;
    // For each entry of m_files: added to be sorted in by the next
    // sortBySize() (insert()'s `toSort`), and not current since.
    std::vector<bool> m_added;
    int m_current = -1;
    QIcon m_currentIcon;
    QIcon m_otherIcon;
    QColor m_currentColor;
    QIcon m_failedIcon;
    QColor m_failedColor;
    QHash<QString, QString> m_failed;   // path -> why it could not be played
};
