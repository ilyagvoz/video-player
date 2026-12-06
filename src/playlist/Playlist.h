#pragma once

#include <QObject>
#include <QStringList>

/// Ordered list of files to play and which one is current.
///
/// STATUS: minimal. The "playlists and controls" task owns this module and
/// will grow it (whole folders, a visible list, reordering, removing).
class Playlist : public QObject
{
    Q_OBJECT
public:
    explicit Playlist(QObject *parent = nullptr);

    /// Replaces the list; the first entry becomes current.
    void setFiles(const QStringList &files);
    /// Adds to the end; if the list was empty the first added becomes current.
    void append(const QStringList &files);
    void clear();

    QStringList files() const { return m_files; }
    int count() const { return int(m_files.size()); }
    bool isEmpty() const { return m_files.isEmpty(); }

    /// -1 when empty.
    int currentIndex() const { return m_current; }
    /// Empty string when empty.
    QString current() const;
    bool setCurrentIndex(int index);

    bool hasNext() const { return m_current >= 0 && m_current + 1 < count(); }
    bool hasPrevious() const { return m_current > 0; }
    /// Moves to the next entry; false (and no change) at the end.
    bool next();
    /// Moves to the previous entry; false (and no change) at the start.
    bool previous();

signals:
    void filesChanged();
    void currentIndexChanged(int index);

private:
    QStringList m_files;
    int m_current = -1;
};
