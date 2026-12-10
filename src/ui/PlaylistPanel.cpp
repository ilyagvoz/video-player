#include "PlaylistPanel.h"

#include "playlist/Playlist.h"
#include "ui/Icons.h"

#include <QDrag>
#include <QDragEnterEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QPainter>
#include <QPixmap>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace {

bool isListKey(const QKeyEvent *key)
{
    switch (key->key()) {
    case Qt::Key_Up:
    case Qt::Key_Down:
        // Alone they play the previous and next item, as everywhere in the
        // window; with Shift they select.
        return key->modifiers() & Qt::ShiftModifier;
    case Qt::Key_Home:
    case Qt::Key_End:
    case Qt::Key_PageUp:
    case Qt::Key_PageDown:
    case Qt::Key_Delete:
    case Qt::Key_Backspace:
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return true;
    default:
        return false;
    }
}

QStringList localPaths(const QMimeData *mime)
{
    QStringList paths;
    if (!mime || !mime->hasUrls())
        return paths;
    for (const QUrl &url : mime->urls()) {
        if (url.isLocalFile())
            paths.append(url.toLocalFile());
    }
    return paths;
}

/// A row: icon and file name, and the file's size at the right edge.
class RowDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const QString size = index.data(Playlist::SizeTextRole).toString();
        if (size.isEmpty()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        const QStyle *style = opt.widget->style();

        // The row's background across its whole width...
        QStyleOptionViewItem row = opt;
        row.text.clear();
        row.icon = QIcon();
        row.features &= ~(QStyleOptionViewItem::HasDisplay | QStyleOptionViewItem::HasDecoration);
        style->drawControl(QStyle::CE_ItemViewItem, &row, painter, opt.widget);

        // ...then the name, elided before the size.
        constexpr int margin = 10;
        const int width = opt.fontMetrics.horizontalAdvance(size);
        QStyleOptionViewItem name = opt;
        name.state &= ~(QStyle::State_Selected | QStyle::State_MouseOver | QStyle::State_HasFocus);
        name.rect.setRight(opt.rect.right() - width - margin);
        style->drawControl(QStyle::CE_ItemViewItem, &name, painter, opt.widget);

        painter->save();
        painter->setFont(opt.font);
        const QVariant color = index.data(Qt::ForegroundRole);
        painter->setPen(color.isValid() ? color.value<QColor>() : QColor(0x9A, 0xA0, 0xAA));
        painter->drawText(opt.rect.adjusted(0, 0, -margin, 0), Qt::AlignRight | Qt::AlignVCenter, size);
        painter->restore();
    }
};

} // namespace

// ---------------------------------------------------------------------------
// PlaylistView

PlaylistView::PlaylistView(QWidget *parent)
    : QListView(parent)
{
    setObjectName(QStringLiteral("PlaylistView"));
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setDragEnabled(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDragDropMode(QAbstractItemView::DragDrop);
    setDragDropOverwriteMode(false);
    setDefaultDropAction(Qt::MoveAction);
    setTextElideMode(Qt::ElideMiddle);
    setItemDelegate(new RowDelegate(this));
    setUniformItemSizes(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setFocusPolicy(Qt::ClickFocus);
    setIconSize(QSize(16, 16));
    connect(this, &QListView::doubleClicked, this, [this](const QModelIndex &index) {
        if (index.isValid())
            emit playRequested(index.row());
    });
}

QList<int> PlaylistView::selectedRows() const
{
    QList<int> rows;
    const QModelIndexList indexes = selectionModel() ? selectionModel()->selectedRows() : QModelIndexList();
    for (const QModelIndex &index : indexes)
        rows.append(index.row());
    std::sort(rows.begin(), rows.end());
    return rows;
}

int PlaylistView::dropRow(const QPoint &pos) const
{
    const int count = model() ? model()->rowCount() : 0;
    const QModelIndex index = indexAt(pos);
    if (!index.isValid())
        return count;
    const QRect rect = visualRect(index);
    return pos.y() < rect.center().y() ? index.row() : index.row() + 1;
}

bool PlaylistView::event(QEvent *event)
{
    // These keys belong to the list while it has focus, not to the window's
    // shortcuts (Return = fullscreen, ...).
    if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (isListKey(key)) {
            event->accept();
            return true;
        }
    }
    return QListView::event(event);
}

void PlaylistView::keyPressEvent(QKeyEvent *event)
{
    switch (event->key()) {
    case Qt::Key_Delete:
    case Qt::Key_Backspace: {
        const QList<int> rows = selectedRows();
        if (!rows.isEmpty())
            emit removeRequested(rows);
        event->accept();
        return;
    }
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (currentIndex().isValid())
            emit playRequested(currentIndex().row());
        event->accept();
        return;
    default:
        QListView::keyPressEvent(event);
    }
}

void PlaylistView::startDrag(Qt::DropActions /*supportedActions*/)
{
    const QModelIndexList indexes = selectionModel()->selectedRows();
    if (indexes.isEmpty() || !model())
        return;
    QMimeData *mime = model()->mimeData(indexes);
    if (!mime)
        return;
    auto *drag = new QDrag(this);
    drag->setMimeData(mime);
    // A small label of what is moved, since the default pixmap of a styled
    // list can be empty.
    const QString text = indexes.size() == 1 ? indexes.first().data().toString()
                                             : tr("%1 items").arg(indexes.size());
    const QFontMetrics fm(font());
    const QString elided = fm.elidedText(text, Qt::ElideMiddle, 260);
    QPixmap pixmap(fm.horizontalAdvance(elided) + 20, fm.height() + 10);
    pixmap.fill(Qt::transparent);
    {
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(QColor(31, 34, 42, 230));
        p.setPen(QColor(255, 255, 255, 40));
        p.drawRoundedRect(pixmap.rect().adjusted(0, 0, -1, -1), 5, 5);
        p.setPen(QColor(236, 236, 236));
        p.drawText(pixmap.rect(), Qt::AlignCenter, elided);
    }
    drag->setPixmap(pixmap);
    drag->setHotSpot(QPoint(-12, -12));
    drag->exec(Qt::MoveAction | Qt::CopyAction, Qt::MoveAction);
    // Whatever exec() returns, nothing is removed here: a move inside the
    // list was already done by dropEvent().
}

bool PlaylistView::acceptable(const QMimeData *mime) const
{
    return mime && (mime->hasFormat(Playlist::rowsMimeType()) || !localPaths(mime).isEmpty());
}

void PlaylistView::dragEnterEvent(QDragEnterEvent *event)
{
    if (!acceptable(event->mimeData())) {
        event->ignore();
        return;
    }
    QListView::dragEnterEvent(event);
    event->setDropAction(event->source() == this ? Qt::MoveAction : Qt::CopyAction);
    event->accept();
}

void PlaylistView::dragMoveEvent(QDragMoveEvent *event)
{
    if (!acceptable(event->mimeData())) {
        event->ignore();
        return;
    }
    QListView::dragMoveEvent(event);   // drop indicator line and auto-scroll
    event->setDropAction(event->source() == this ? Qt::MoveAction : Qt::CopyAction);
    event->accept();
}

void PlaylistView::dropEvent(QDropEvent *event)
{
    const QPoint pos = event->position().toPoint();
    const int row = dropRow(pos);
    const QMimeData *mime = event->mimeData();
    if (event->source() == this && mime->hasFormat(Playlist::rowsMimeType())) {
        QList<int> rows;
        const QList<QByteArray> parts = mime->data(Playlist::rowsMimeType()).split(',');
        for (const QByteArray &part : parts) {
            bool ok = false;
            const int r = part.toInt(&ok);
            if (ok)
                rows.append(r);
        }
        auto *playlist = qobject_cast<Playlist *>(model());
        if (playlist && !rows.isEmpty()) {
            const int first = playlist->move(rows, row);
            if (first >= 0) {
                // Keep the moved rows selected where they landed.
                const QModelIndex top = playlist->index(first);
                const QModelIndex bottom = playlist->index(first + int(rows.size()) - 1);
                selectionModel()->select(QItemSelection(top, bottom), QItemSelectionModel::ClearAndSelect);
                selectionModel()->setCurrentIndex(top, QItemSelectionModel::NoUpdate);
            }
        }
        event->setDropAction(Qt::MoveAction);
        event->accept();
    } else {
        const QStringList paths = localPaths(mime);
        if (!paths.isEmpty()) {
            emit pathsDropped(paths, row);
            event->setDropAction(Qt::CopyAction);
            event->accept();
        } else {
            event->ignore();
        }
    }
    stopAutoScroll();
    setState(NoState);
    viewport()->update();
}

// ---------------------------------------------------------------------------
// PlaylistPanel

PlaylistPanel::PlaylistPanel(Playlist *playlist, QWidget *parent)
    : QWidget(parent)
    , m_playlist(playlist)
    , m_view(new PlaylistView(this))
    , m_count(new QLabel(this))
    , m_hint(new QLabel(this))
{
    setObjectName(QStringLiteral("PlaylistPanel"));
    setAttribute(Qt::WA_StyledBackground);
    setAcceptDrops(true);

    auto *title = new QLabel(tr("Playlist"), this);
    title->setObjectName(QStringLiteral("PlaylistTitle"));
    m_count->setObjectName(QStringLiteral("PlaylistCount"));

    const auto makeButton = [this](const QString &name, const QString &icon,
                                   QStyle::StandardPixmap fallback, const QString &tip) {
        auto *button = new QToolButton(this);
        button->setObjectName(name);
        button->setIcon(vpIcon(icon, fallback));
        button->setIconSize(QSize(18, 18));
        button->setToolTip(tip);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        return button;
    };
    QToolButton *add = makeButton(QStringLiteral("PlaylistAddButton"), QStringLiteral("add"),
                                  QStyle::SP_FileDialogNewFolder, tr("Add files…"));
    QToolButton *clear = makeButton(QStringLiteral("PlaylistClearButton"), QStringLiteral("clear"),
                                    QStyle::SP_DialogResetButton, tr("Clear the playlist"));
    QToolButton *close = makeButton(QStringLiteral("PlaylistCloseButton"), QStringLiteral("close"),
                                    QStyle::SP_TitleBarCloseButton,
                                    tr("Hide the playlist (%1)").arg(QKeySequence(QStringLiteral("P")).toString(QKeySequence::NativeText)));
    connect(add, &QToolButton::clicked, this, &PlaylistPanel::addRequested);
    connect(clear, &QToolButton::clicked, this, &PlaylistPanel::clearRequested);
    connect(close, &QToolButton::clicked, this, &PlaylistPanel::closeRequested);

    auto *header = new QHBoxLayout;
    header->setContentsMargins(10, 8, 6, 4);
    header->setSpacing(4);
    header->addWidget(title);
    header->addWidget(m_count);
    header->addStretch(1);
    header->addWidget(add);
    header->addWidget(clear);
    header->addWidget(close);

    m_view->setModel(playlist);
    // Every row gets an icon of the same size (the playing one shows
    // "now playing"), so the names line up.
    QPixmap blank(16, 16);
    blank.fill(Qt::transparent);
    playlist->setOtherIcon(QIcon(blank));
    playlist->setCurrentStyle(vpIcon(QStringLiteral("now-playing"), QStyle::SP_MediaPlay), QColor(0xFF, 0x8A, 0x3D));

    m_hint->setObjectName(QStringLiteral("PlaylistDropHint"));
    m_hint->setWordWrap(true);
    m_hint->setAlignment(Qt::AlignCenter);
    m_hint->setTextFormat(Qt::PlainText);

    connect(m_view, &PlaylistView::playRequested, this, &PlaylistPanel::playRequested);
    connect(m_view, &PlaylistView::removeRequested, this, &PlaylistPanel::removeRequested);
    connect(m_view, &PlaylistView::pathsDropped, this, &PlaylistPanel::pathsDropped);
    connect(playlist, &Playlist::filesChanged, this, &PlaylistPanel::updateCount);
    connect(playlist, &Playlist::currentIndexChanged, this, &PlaylistPanel::revealCurrent);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addLayout(header);
    layout->addWidget(m_view, 1);
    layout->addWidget(m_hint);

    updateCount();
}

void PlaylistPanel::revealCurrent()
{
    const int row = m_playlist->currentIndex();
    if (row >= 0)
        m_view->scrollTo(m_playlist->index(row));
}

void PlaylistPanel::updateCount()
{
    const int n = m_playlist->count();
    m_count->setText(n == 0 ? QString() : n == 1 ? tr("1 item") : tr("%1 items").arg(n));
    m_hint->setText(n == 0 ? tr("Drop files or folders here")
                           : tr("Drop files or folders here to add · Drag to reorder · Delete removes"));
}

void PlaylistPanel::dragEnterEvent(QDragEnterEvent *event)
{
    // Over the header or the hint: add at the end.
    if (!localPaths(event->mimeData()).isEmpty()) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    } else {
        event->ignore();
    }
}

void PlaylistPanel::dropEvent(QDropEvent *event)
{
    const QStringList paths = localPaths(event->mimeData());
    if (paths.isEmpty()) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    emit pathsDropped(paths, -1);
}

void PlaylistPanel::mousePressEvent(QMouseEvent *event)
{
    event->accept();   // not a click on the video behind
}

void PlaylistPanel::mouseDoubleClickEvent(QMouseEvent *event)
{
    event->accept();
}

void PlaylistPanel::wheelEvent(QWheelEvent *event)
{
    event->accept();   // not a volume change on the video behind
}
