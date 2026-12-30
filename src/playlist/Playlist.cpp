#include "Playlist.h"

#include "MediaFiles.h"
#include "PlainToolTip.h"
#include "player/CloudFiles.h"

#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QLocale>
#include <QMimeData>
#include <QPersistentModelIndex>
#include <QSet>
#include <QUrl>

#include <algorithm>
#include <utility>
#include <vector>

namespace {

// A drag of rows also knows the entries themselves, so the drop moves them
// wherever rows added meanwhile have pushed them. Inside the app the drop
// gets this very object; anything else reads the row numbers.
class RowsMimeData : public QMimeData
{
public:
    QList<QPersistentModelIndex> entries;
};

QString displayName(const QString &path)
{
    const QUrl url(path);
    if (!url.isLocalFile() && url.isValid() && url.scheme().size() > 1) {
        // A URL (http://, ...): show its last part, or all of it.
        const QString name = url.fileName();
        return name.isEmpty() ? path : name;
    }
    const QString name = QFileInfo(url.isLocalFile() ? url.toLocalFile() : path).fileName();
    return name.isEmpty() ? path : name;
}

QList<int> validSortedRows(const QList<int> &rows, int count)
{
    QList<int> out;
    for (int row : rows) {
        if (row >= 0 && row < count)
            out.append(row);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace

Playlist::Playlist(QObject *parent)
    : QAbstractListModel(parent)
{
}

void Playlist::setFiles(const QStringList &files)
{
    beginResetModel();
    m_files = files;
    m_added.assign(size_t(m_files.size()), false);
    m_current = m_files.isEmpty() ? -1 : 0;
    endResetModel();
    emit filesChanged();
    emit currentIndexChanged(m_current);
}

void Playlist::append(const QStringList &files, bool toSort)
{
    insert(count(), files, toSort);
}

int Playlist::insert(int row, const QStringList &files, bool toSort)
{
    if (row < 0 || row > count())
        row = count();
    if (files.isEmpty())
        return row;
    const bool wasEmpty = m_files.isEmpty();
    beginInsertRows(QModelIndex(), row, row + int(files.size()) - 1);
    for (qsizetype i = 0; i < files.size(); ++i)
        m_files.insert(row + i, files.at(i));
    m_added.insert(m_added.begin() + row, size_t(files.size()), toSort);
    if (m_current >= row)
        m_current += int(files.size());
    endInsertRows();
    emit filesChanged();
    if (wasEmpty) {
        m_current = 0;
        currentPlays();
        emitRowChanged(0);
        emit currentIndexChanged(m_current);
    } else if (m_current >= row + files.size()) {
        emit currentIndexChanged(m_current);
    }
    return row;
}

void Playlist::remove(const QList<int> &rows)
{
    const QList<int> sorted = validSortedRows(rows, count());
    if (sorted.isEmpty())
        return;
    const int oldCurrent = m_current;
    bool currentGone = false;
    int removedBefore = 0;
    for (int row : sorted) {
        if (row < oldCurrent)
            ++removedBefore;
        else if (row == oldCurrent)
            currentGone = true;
    }
    // Remove from the bottom up so the row numbers stay valid.
    for (auto it = sorted.crbegin(); it != sorted.crend(); ++it) {
        beginRemoveRows(QModelIndex(), *it, *it);
        m_files.removeAt(*it);
        m_added.erase(m_added.begin() + *it);
        endRemoveRows();
    }
    int newCurrent = -1;
    if (oldCurrent >= 0) {
        newCurrent = oldCurrent - removedBefore;   // the entry that followed it, if gone
        if (newCurrent >= count())
            newCurrent = -1;
    }
    m_current = newCurrent;
    currentPlays();
    emit filesChanged();
    if (currentGone) {
        emitRowChanged(m_current);
        emit currentIndexChanged(m_current);
        emit currentRemoved();
    } else if (newCurrent != oldCurrent) {
        emit currentIndexChanged(m_current);
    }
}

int Playlist::move(const QList<int> &rows, int destination)
{
    const QList<int> sorted = validSortedRows(rows, count());
    if (sorted.isEmpty())
        return -1;
    destination = std::clamp(destination, 0, count());

    // The new order, as old row numbers.
    std::vector<int> moved;
    std::vector<int> rest;
    int destInRest = 0;
    for (int i = 0; i < count(); ++i) {
        if (std::binary_search(sorted.cbegin(), sorted.cend(), i)) {
            moved.push_back(i);
        } else {
            rest.push_back(i);
            if (i < destination)
                ++destInRest;
        }
    }
    rest.insert(rest.begin() + destInRest, moved.begin(), moved.end());
    bool same = true;
    for (int i = 0; i < int(rest.size()); ++i)
        same = same && rest[size_t(i)] == i;
    if (same)
        return destInRest;
    emit rowsAboutToMove(sorted);
    // Rows put in a place by hand stay there: they count as listed, not
    // as added to be sorted in (sortBySize()).
    for (int row : sorted)
        m_added[size_t(row)] = false;
    reorder(rest);
    return destInRest;
}

void Playlist::sortBySize()
{
    // Only what is still to come moves: the rows up to the current one,
    // played or playing, stay where they are, so nothing added goes above
    // the file that plays (where Next would never reach it) and Next never
    // goes back to files played already (the walk of 17 December). The
    // rows listed after it keep their order too, the list's or one the
    // person made (rows dragged, files dropped on a row): only the files
    // added since the last sort move, sorted among themselves from the
    // biggest to the smallest, each going in before the first listed file
    // still to come that it sorts before. In a list in size order that is
    // their place by size. A file added above the current row (where an
    // add was to go while another file was picked) goes among those to
    // come too, so it isn't skipped, unless it has played (currentPlays()).
    // With no current entry, all of the list is still to come.
    const int n = count();
    std::vector<qint64> sizes;
    sizes.reserve(size_t(n));
    for (const QString &file : std::as_const(m_files))
        sizes.push_back(media::knownSize(file));
    std::vector<int> order;
    order.reserve(size_t(n));
    std::vector<int> listed;
    std::vector<int> added;
    for (int row = 0; row < n; ++row) {
        if (row == m_current || (row < m_current && !m_added[size_t(row)]))
            order.push_back(row);
        else
            (m_added[size_t(row)] ? added : listed).push_back(row);
    }
    // Among files of one size, those of one add keep their order (a drop's
    // order, by name, is set already).
    std::stable_sort(added.begin(), added.end(),
                     [&sizes](int a, int b) { return sizes[size_t(a)] > sizes[size_t(b)]; });
    // `a` (added) goes before `l` (listed): bigger, or of the same known
    // size and before it by media::sameSizeCompare() (a file dropped on a
    // list in name order takes its place by name, "Ep 1" before "Ep 2" and
    // "Ep 10"). Of unknown size, after those listed.
    const auto goesBefore = [&](int a, int l) {
        const qint64 sa = sizes[size_t(a)];
        const qint64 sl = sizes[size_t(l)];
        if (sa != sl)
            return sa > sl;
        return sa >= 0 && media::sameSizeCompare(m_files.at(a), m_files.at(l)) < 0;
    };
    size_t l = 0;
    size_t a = 0;
    while (l < listed.size() || a < added.size()) {
        const bool takeAdded = a < added.size() && (l == listed.size() || goesBefore(added[a], listed[l]));
        order.push_back(takeAdded ? added[a++] : listed[l++]);
    }
    std::fill(m_added.begin(), m_added.end(), false);
    if (!std::is_sorted(order.begin(), order.end()))
        reorder(order);
}

void Playlist::reorder(const std::vector<int> &order)
{
    // A layout change, not a reset: rows that others keep track of (the
    // panel's selection, where a folder still being read adds its files)
    // follow their entries.
    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    std::vector<int> newRow(order.size());
    QStringList files;
    files.reserve(qsizetype(order.size()));
    std::vector<bool> added(order.size());
    for (int i = 0; i < int(order.size()); ++i) {
        newRow[size_t(order[size_t(i)])] = i;
        files.append(m_files.at(order[size_t(i)]));
        added[size_t(i)] = m_added[size_t(order[size_t(i)])];
    }
    const int oldCurrent = m_current;
    m_files = files;
    m_added = std::move(added);
    if (m_current >= 0)
        m_current = newRow[size_t(m_current)];
    const QModelIndexList from = persistentIndexList();
    QModelIndexList to;
    to.reserve(from.size());
    for (const QModelIndex &index : from)
        to.append(index.isValid() && index.row() < int(newRow.size()) ? this->index(newRow[size_t(index.row())])
                                                                      : QModelIndex());
    changePersistentIndexList(from, to);
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
    emit filesChanged();
    if (m_current != oldCurrent)
        emit currentIndexChanged(m_current);
}

void Playlist::clear()
{
    setFiles({});
}

QString Playlist::fileAt(int row) const
{
    return row >= 0 && row < count() ? m_files.at(row) : QString();
}

QString Playlist::current() const
{
    return fileAt(m_current);
}

bool Playlist::setCurrentIndex(int index)
{
    if (index < 0 || index >= count())
        return false;
    changeCurrent(index);
    return true;
}

bool Playlist::next()
{
    return hasNext() && setCurrentIndex(m_current + 1);
}

bool Playlist::previous()
{
    return hasPrevious() && setCurrentIndex(m_current - 1);
}

void Playlist::changeCurrent(int index)
{
    if (index == m_current)
        return;
    const int old = m_current;
    m_current = index;
    currentPlays();
    emitRowChanged(old);
    emitRowChanged(m_current);
    emit currentIndexChanged(m_current);
}

void Playlist::currentPlays()
{
    // A file added by a folder still being read can play before the read
    // ends and sorts it in: once played, it stays where it played, before
    // the current row, and Next never goes back to it.
    if (m_current >= 0 && m_current < int(m_added.size()))
        m_added[size_t(m_current)] = false;
}

void Playlist::emitRowChanged(int row)
{
    if (row >= 0 && row < count()) {
        const QModelIndex idx = index(row);
        emit dataChanged(idx, idx);
    }
}

void Playlist::setCurrentStyle(const QIcon &icon, const QColor &color)
{
    m_currentIcon = icon;
    m_currentColor = color;
    emitRowChanged(m_current);
}

void Playlist::setOtherIcon(const QIcon &icon)
{
    m_otherIcon = icon;
    if (count() > 0)
        emit dataChanged(index(0), index(count() - 1), {Qt::DecorationRole});
}

void Playlist::setFailedStyle(const QIcon &icon, const QColor &color)
{
    m_failedIcon = icon;
    m_failedColor = color;
    if (!m_failed.isEmpty() && count() > 0)
        emit dataChanged(index(0), index(count() - 1));
}

void Playlist::setFailed(const QString &path, const QString &reason)
{
    if (path.isEmpty() || m_failed.value(path) == reason)
        return;
    m_failed.insert(path, reason);
    for (int row = 0; row < count(); ++row) {
        if (m_files.at(row) == path)
            emitRowChanged(row);
    }
}

void Playlist::setFailed(const QStringList &paths, const QString &reason)
{
    QSet<QString> changed;
    for (const QString &path : paths) {
        if (path.isEmpty() || m_failed.value(path) == reason)
            continue;
        m_failed.insert(path, reason);
        changed.insert(path);
    }
    if (changed.isEmpty())
        return;
    int first = -1;
    int last = -1;
    for (int row = 0; row < count(); ++row) {
        if (changed.contains(m_files.at(row))) {
            if (first < 0)
                first = row;
            last = row;
        }
    }
    if (first >= 0)
        emit dataChanged(index(first), index(last));
}

void Playlist::clearFailed(const QString &path)
{
    if (m_failed.remove(path) == 0)
        return;
    for (int row = 0; row < count(); ++row) {
        if (m_files.at(row) == path)
            emitRowChanged(row);
    }
}

int Playlist::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : count();
}

QVariant Playlist::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= count())
        return {};
    const QString &path = m_files.at(index.row());
    const bool isCurrent = index.row() == m_current;
    // A file that could not be played: nothing plays from it, so its mark
    // shows even on the current row (which stays bold).
    const auto failed = m_failed.constFind(path);
    const bool isFailed = failed != m_failed.constEnd();
    switch (role) {
    case Qt::DisplayRole:
        return displayName(path);
    case SizeTextRole: {
        const qint64 size = media::knownSize(path);
        // Units of 1024, as Explorer counts.
        return size < 0 ? QString() : QLocale().formattedDataSize(size, 2, QLocale::DataSizeTraditionalFormat);
    }
    case Qt::AccessibleTextRole:
        // What a screen reader says of the row: the playing file and one
        // that can't be played are told apart by colour and a mark alone.
        if (isFailed)
            return tr("%1, can't be played").arg(displayName(path));
        if (isCurrent)
            return tr("%1, playing").arg(displayName(path));
        return displayName(path);
    case Qt::AccessibleDescriptionRole:
        if (isFailed)
            return tr("Can't play: %1").arg(failed.value());
        return {};
    case Qt::ToolTipRole:
        if (isFailed)
            return plainToolTip(tr("%1\nCan't play: %2").arg(QDir::toNativeSeparators(path), failed.value()));
        if (cloudfiles::isCloudOnly(path))
            return plainToolTip(tr("%1\nIn the cloud, not on this computer yet: it downloads when you play it")
                                    .arg(QDir::toNativeSeparators(path)));
        return plainToolTip(QDir::toNativeSeparators(path));
    case PathRole:
        return path;
    case IsCurrentRole:
        return isCurrent;
    case Qt::FontRole:
        if (isCurrent) {
            QFont font;
            font.setBold(true);
            return font;
        }
        return {};
    case Qt::ForegroundRole:
        if (isFailed && m_failedColor.isValid())
            return m_failedColor;
        if (isCurrent && m_currentColor.isValid())
            return m_currentColor;
        return {};
    case Qt::DecorationRole:
        if (isFailed && !m_failedIcon.isNull())
            return m_failedIcon;
        if (isCurrent && !m_currentIcon.isNull())
            return m_currentIcon;
        if (!m_otherIcon.isNull())
            return m_otherIcon;
        return {};
    default:
        return {};
    }
}

Qt::ItemFlags Playlist::flags(const QModelIndex &index) const
{
    // Rows are not drop targets themselves, so a drop lands between rows;
    // the list as a whole (the invalid index) accepts drops.
    if (!index.isValid())
        return Qt::ItemIsDropEnabled;
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled
           | Qt::ItemNeverHasChildren;
}

Qt::DropActions Playlist::supportedDropActions() const
{
    return Qt::MoveAction | Qt::CopyAction;
}

Qt::DropActions Playlist::supportedDragActions() const
{
    return Qt::MoveAction;
}

QString Playlist::rowsMimeType()
{
    return QStringLiteral("application/x-videoplayer-playlist-rows");
}

QStringList Playlist::mimeTypes() const
{
    return {rowsMimeType(), QStringLiteral("text/uri-list")};
}

QMimeData *Playlist::mimeData(const QModelIndexList &indexes) const
{
    QStringList rows;
    QList<int> sorted;
    for (const QModelIndex &idx : indexes) {
        if (idx.isValid())
            sorted.append(idx.row());
    }
    sorted = validSortedRows(sorted, count());
    for (int row : sorted)
        rows.append(QString::number(row));
    auto *mime = new RowsMimeData;
    mime->setData(rowsMimeType(), rows.join(QLatin1Char(',')).toLatin1());
    for (int row : sorted)
        mime->entries.append(QPersistentModelIndex(index(row)));
    return mime;
}

QList<int> Playlist::draggedRows(const QMimeData *mime) const
{
    QList<int> rows;
    if (!mime)
        return rows;
    if (const auto *ours = dynamic_cast<const RowsMimeData *>(mime)) {
        for (const QPersistentModelIndex &entry : ours->entries) {
            if (entry.isValid() && entry.model() == this)
                rows.append(entry.row());
        }
        return validSortedRows(rows, count());
    }
    const QList<QByteArray> parts = mime->data(rowsMimeType()).split(',');
    for (const QByteArray &part : parts) {
        bool ok = false;
        const int r = part.toInt(&ok);
        if (ok)
            rows.append(r);
    }
    return validSortedRows(rows, count());
}
