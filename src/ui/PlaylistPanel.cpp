#include "PlaylistPanel.h"

#include "player/CloudFiles.h"
#include "playlist/Playlist.h"
#include "ui/Accessibility.h"
#include "ui/Icons.h"

#include <QContextMenuEvent>
#include <QDrag>
#include <QDragEnterEvent>
#include <QFileInfo>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPersistentModelIndex>
#include <QPixmap>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <iterator>
#include <optional>
#include <utility>

namespace {

/// What the list's own keys do while it has the keyboard.
enum class ListCommand { Play, Remove, MoveUp, MoveDown };

struct ListKey
{
    ListCommand command;
    QKeyCombination key;
    bool anyModifiers;   // false: exactly the modifiers named
};

// The list's own keys: one table for what they do (keyPressEvent,
// isListKey) and for the Keyboard Shortcuts list (PlaylistView::keyHelp),
// so the list names every one. Alt+Up and Alt+Down (Option on a Mac) move
// the chosen rows, as a drag does with the mouse; no window key uses them.
constexpr ListKey listKeys[] = {
    {ListCommand::Play, QKeyCombination(Qt::Key_Return), true},
    {ListCommand::Play, QKeyCombination(Qt::Key_Enter), true},
    {ListCommand::Remove, QKeyCombination(Qt::Key_Delete), true},
    {ListCommand::Remove, QKeyCombination(Qt::Key_Backspace), true},
    {ListCommand::MoveUp, Qt::ALT | Qt::Key_Up, false},
    {ListCommand::MoveDown, Qt::ALT | Qt::Key_Down, false},
};

// The keys that walk the list (QListView's own), besides Up and Down.
constexpr Qt::Key walkKeys[] = {Qt::Key_Home, Qt::Key_End, Qt::Key_PageUp, Qt::Key_PageDown};

std::optional<ListCommand> commandFor(const QKeyEvent *event)
{
    const Qt::KeyboardModifiers modifiers = event->modifiers() & ~Qt::KeypadModifier;
    for (const ListKey &k : listKeys) {
        if (k.key.key() == event->key() && (k.anyModifiers || k.key.keyboardModifiers() == modifiers))
            return k.command;
    }
    return std::nullopt;
}

/// `arrows`: whether plain Up and Down belong to the list.
bool isListKey(const QKeyEvent *key, bool arrows)
{
    // With Alt, Ctrl or Cmd held it is a window command (Alt+Enter is full
    // screen); Shift still extends the selection.
    if (key->modifiers() & (Qt::AltModifier | Qt::ControlModifier | Qt::MetaModifier))
        return false;
    if (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down)
        return arrows || (key->modifiers() & Qt::ShiftModifier);
    if (std::find(std::begin(walkKeys), std::end(walkKeys), key->key()) != std::end(walkKeys))
        return true;
    return commandFor(key).has_value();   // Return, Enter, Delete, Backspace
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

/// The mark of a file that could not be played: a white "!" on an amber
/// disc (the colour of the bar's messages), drawn here so it needs no file.
QIcon failedIcon()
{
    QIcon icon;
    for (const qreal ratio : {1.0, 2.0}) {
        QPixmap pixmap(QSize(16, 16) * ratio);
        pixmap.setDevicePixelRatio(ratio);
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0xFF, 0xB5, 0x47));
        p.drawEllipse(QRectF(1.5, 1.5, 13, 13));
        p.setBrush(QColor(0x1A, 0x1C, 0x20));
        p.drawRoundedRect(QRectF(7, 4, 2, 5.5), 1, 1);
        p.drawEllipse(QRectF(7, 10.5, 2, 2));
        p.end();
        icon.addPixmap(pixmap);
    }
    return icon;
}

/// A selected row keeps its own text colour: the playing file's orange (and
/// an unplayable file's dimmed grey) used to turn white once its row was
/// clicked, so the file that plays no longer stood out (the first-use walk
/// of 7 December). The file's size, if known, is at the right edge, after a
/// cloud if the file is in the cloud (iCloud, OneDrive) but not on this
/// computer (CloudFiles.h).
class RowColourDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QString size = index.data(Playlist::SizeTextRole).toString();
        // Asked as each row is drawn, so only of the rows in view.
        if (cloudfiles::isCloudOnly(index.data(Playlist::PathRole).toString())) {
            size = size.isEmpty() ? QStringLiteral("\u2601\uFE0E") : QStringLiteral("\u2601\uFE0E ") + size;
            m_drewCloud = true;
        }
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

    /// A row with a cloud was drawn since the last call.
    bool takeDrewCloud() { return std::exchange(m_drewCloud, false); }

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        const QVariant foreground = index.data(Qt::ForegroundRole);
        if (foreground.canConvert<QBrush>())
            option->palette.setBrush(QPalette::HighlightedText, qvariant_cast<QBrush>(foreground));
    }

private:
    mutable bool m_drewCloud = false;
};

} // namespace

// ---------------------------------------------------------------------------
// PlaylistView

PlaylistView::PlaylistView(QWidget *parent)
    : QListView(parent)
{
    setObjectName(QStringLiteral("PlaylistView"));
    auto *delegate = new RowColourDelegate(this);
    setItemDelegate(delegate);
    // Nobody says when a file has come from the cloud: rows drawn with one
    // are drawn again now and then.
    auto *clouds = new QTimer(this);
    connect(clouds, &QTimer::timeout, this, [this, delegate] {
        if (isVisible() && delegate->takeDrewCloud())
            viewport()->update();
    });
    clouds->start(2000);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setDragEnabled(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDragDropMode(QAbstractItemView::DragDrop);
    setDragDropOverwriteMode(false);
    setDefaultDropAction(Qt::MoveAction);
    setTextElideMode(Qt::ElideMiddle);
    setUniformItemSizes(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Tab reaches it too (it was a click alone), so the keyboard can pick a
    // file, remove it and move it.
    setFocusPolicy(Qt::StrongFocus);
    setIconSize(QSize(16, 16));
    setAccessibleName(tr("Playlist"));
    setAccessibleDescription(tr("Return plays the file, Delete removes it, %1 and %2 move it")
                                 .arg(QKeySequence(Qt::ALT | Qt::Key_Up).toString(QKeySequence::NativeText),
                                      QKeySequence(Qt::ALT | Qt::Key_Down).toString(QKeySequence::NativeText)));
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
    // shortcuts (Return = fullscreen, ...). Up and Down only after Tab
    // brought the keyboard here; after a click they play the next and
    // previous file, as everywhere in the window.
    if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (isListKey(key, m_tabbedInto)) {
            event->accept();
            return true;
        }
    }
    return QListView::event(event);
}

void PlaylistView::focusInEvent(QFocusEvent *event)
{
    QListView::focusInEvent(event);
    if (event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason)
        m_tabbedInto = true;
    else if (event->reason() == Qt::MouseFocusReason)
        m_tabbedInto = false;
    // Reached by Tab with nothing chosen: choose the playing file (else the
    // first), so the row the keys act on shows, as a click shows it. The
    // list draws no focus frame of its own.
    const bool byKeyboard = event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason;
    if (!byKeyboard || !model() || model()->rowCount() == 0 || !selectedRows().isEmpty())
        return;
    QModelIndex row;
    if (auto *playlist = qobject_cast<Playlist *>(model()); playlist && playlist->currentIndex() >= 0)
        row = model()->index(playlist->currentIndex(), 0);
    if (!row.isValid())
        row = model()->index(0, 0);
    selectionModel()->setCurrentIndex(row, QItemSelectionModel::ClearAndSelect);
    scrollTo(row);
}

void PlaylistView::moveSelected(int by)
{
    auto *playlist = qobject_cast<Playlist *>(model());
    const QList<int> rows = selectedRows();
    if (!playlist || rows.isEmpty())
        return;
    // One row up: before the row above the first; one down: before the row
    // two below the last. The rows stay chosen where they land.
    const int destination = by < 0 ? rows.first() - 1 : rows.last() + 2;
    if (destination < 0 || destination > playlist->count())
        return;
    const int first = playlist->move(rows, destination);
    if (first < 0)
        return;
    const QModelIndex top = playlist->index(first);
    const QModelIndex bottom = playlist->index(first + int(rows.size()) - 1);
    selectionModel()->select(QItemSelection(top, bottom), QItemSelectionModel::ClearAndSelect);
    selectionModel()->setCurrentIndex(by < 0 ? top : bottom, QItemSelectionModel::NoUpdate);
    scrollTo(by < 0 ? top : bottom);
}

void PlaylistView::keyPressEvent(QKeyEvent *event)
{
    const std::optional<ListCommand> command = commandFor(event);
    if (!command) {
        QListView::keyPressEvent(event);
        return;
    }
    switch (*command) {
    case ListCommand::MoveUp:
        moveSelected(-1);
        break;
    case ListCommand::MoveDown:
        moveSelected(1);
        break;
    case ListCommand::Remove: {
        const QList<int> rows = selectedRows();
        if (!rows.isEmpty())
            emit removeRequested(rows);
        break;
    }
    case ListCommand::Play:
        if (currentIndex().isValid())
            emit playRequested(currentIndex().row());
        break;
    }
    event->accept();
}

QList<PlaylistView::KeyHelp> PlaylistView::keyHelp()
{
    const auto keysOf = [](ListCommand command) {
        QList<QKeySequence> keys;
        for (const ListKey &k : listKeys) {
            if (k.command == command)
                keys.append(QKeySequence(k.key));
        }
        return keys;
    };
    QList<KeyHelp> help = {
        {tr("Play the chosen file"), keysOf(ListCommand::Play)},
        {tr("Remove the chosen files"), keysOf(ListCommand::Remove)},
        {tr("Move the chosen files up"), keysOf(ListCommand::MoveUp)},
        {tr("Move the chosen files down"), keysOf(ListCommand::MoveDown)},
    };
    // What the list does itself with the keys isListKey gives it.
    QList<QKeySequence> walk = {QKeySequence(Qt::Key_Up), QKeySequence(Qt::Key_Down)};
    for (Qt::Key key : walkKeys)
        walk.append(QKeySequence(key));
    help.append({tr("Choose a file (after Tab into the list)"), walk});
    help.append({tr("Choose more files"),
                 {QKeySequence(Qt::SHIFT | Qt::Key_Up), QKeySequence(Qt::SHIFT | Qt::Key_Down)}});
#ifndef Q_OS_MACOS
    // A Mac's keyboard has no Menu key.
    help.append({tr("The chosen file's menu (Play, Remove)"), {QKeySequence(Qt::Key_Menu)}});
#endif
    return help;
}

void PlaylistView::contextMenuEvent(QContextMenuEvent *event)
{
    // A right-click on a row offers what can be done to that file: the
    // first-use walk of 11 December right-clicked a row to remove it and got
    // the window's menu, with nothing about the row. Off the rows (below the
    // last), the window's menu still opens.
    QModelIndex row;
    if (event->reason() == QContextMenuEvent::Mouse) {
        row = indexAt(event->pos());   // the viewport hands its own position on
        if (row.isValid() && !selectionModel()->isSelected(row))
            selectionModel()->setCurrentIndex(row, QItemSelectionModel::ClearAndSelect);
    } else {
        // The Menu key: the chosen rows.
        row = currentIndex();
    }
    const QModelIndexList chosen = selectionModel()->selectedRows();
    if (!row.isValid() || chosen.isEmpty()) {
        event->ignore();
        return;
    }
    // The menu stays open as long as the person reads it, and the list can
    // change meanwhile: a folder still being read sorts its later files in
    // (biggest first), and the rows move. Plain row numbers would then play
    // or remove another file (the check of #252 saw Remove take out the
    // playing file). Persistent indexes follow each file. If the file
    // clicked has gone, the menu does nothing; other chosen files that have
    // gone are left out.
    const QPersistentModelIndex clicked(row);
    QList<QPersistentModelIndex> files;
    for (const QModelIndex &index : chosen)
        files.append(QPersistentModelIndex(index));
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("PlaylistRowMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    QAction *play = menu->addAction(tr("Play"), this, [this, clicked] {
        if (clicked.isValid())
            emit playRequested(clicked.row());
    });
    play->setObjectName(QStringLiteral("PlaylistRowPlay"));
    QAction *remove = menu->addAction(files.size() == 1 ? tr("Remove from Playlist")
                                                        : tr("Remove %1 Files from Playlist").arg(files.size()),
                                      this, [this, clicked, files] {
        if (!clicked.isValid())
            return;   // the file clicked has gone: the menu was about it
        QList<int> rows;
        for (const QPersistentModelIndex &file : files) {
            if (file.isValid())
                rows.append(file.row());
        }
        std::sort(rows.begin(), rows.end());
        if (!rows.isEmpty())
            emit removeRequested(rows);
    });
    remove->setObjectName(QStringLiteral("PlaylistRowRemove"));
    // The key that does the same, as the window's menu shows its keys: the
    // Mac's delete key is Backspace.
#ifdef Q_OS_MACOS
    remove->setShortcut(QKeySequence(Qt::Key_Backspace));
#else
    remove->setShortcut(QKeySequence(Qt::Key_Delete));
#endif
    remove->setShortcutVisibleInContextMenu(true);
    menu->popup(event->globalPos());
    event->accept();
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
        auto *playlist = qobject_cast<Playlist *>(model());
        // The rows as they are now: a folder still being read may have
        // added rows above them since the drag started.
        const QList<int> rows = playlist ? playlist->draggedRows(mime) : QList<int>();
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
            if (!event->source())   // Qt's word for a drag from another app
                emit droppedFromAnotherApp();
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
        access::makeKeyboardButton(button);
        return button;
    };
    QToolButton *add = makeButton(QStringLiteral("PlaylistAddButton"), QStringLiteral("add"),
                                  QStyle::SP_FileDialogNewFolder, tr("Add files…"));
    // A folder: the list's "+" picks files, and Open Folder replaces the
    // list (the first-use walk of 14 December).
    QToolButton *addFolder = makeButton(QStringLiteral("PlaylistAddFolderButton"), QStringLiteral("folder"),
                                        QStyle::SP_DirIcon, tr("Add a folder…"));
    QToolButton *clear = makeButton(QStringLiteral("PlaylistClearButton"), QStringLiteral("clear"),
                                    QStyle::SP_DialogResetButton, tr("Clear the playlist"));
    QToolButton *close = makeButton(QStringLiteral("PlaylistCloseButton"), QStringLiteral("close"),
                                    QStyle::SP_TitleBarCloseButton,
                                    tr("Hide the playlist (%1)").arg(QKeySequence(QStringLiteral("P")).toString(QKeySequence::NativeText)));
    add->setAccessibleName(tr("Add files"));
    addFolder->setAccessibleName(tr("Add folder"));
    clear->setAccessibleName(tr("Clear playlist"));
    close->setAccessibleName(tr("Hide playlist"));
    m_add = add;
    m_addFolder = addFolder;
    m_clear = clear;
    m_close = close;
    connect(add, &QToolButton::clicked, this, &PlaylistPanel::addRequested);
    connect(addFolder, &QToolButton::clicked, this, &PlaylistPanel::addFolderRequested);
    connect(clear, &QToolButton::clicked, this, &PlaylistPanel::clearRequested);
    connect(close, &QToolButton::clicked, this, &PlaylistPanel::closeRequested);

    auto *header = new QHBoxLayout;
    header->setContentsMargins(10, 8, 6, 4);
    header->setSpacing(4);
    header->addWidget(title);
    header->addWidget(m_count);
    header->addStretch(1);
    header->addWidget(add);
    header->addWidget(addFolder);
    header->addWidget(clear);
    header->addWidget(close);

    m_view->setModel(playlist);
    // Every row gets an icon of the same size (the playing one shows
    // "now playing"), so the names line up.
    QPixmap blank(16, 16);
    blank.fill(Qt::transparent);
    playlist->setOtherIcon(QIcon(blank));
    playlist->setCurrentStyle(vpIcon(QStringLiteral("now-playing"), QStyle::SP_MediaPlay), QColor(0xFF, 0x8A, 0x3D));
    // A file that could not be played: dimmed, with a warning mark; its
    // tooltip says why.
    playlist->setFailedStyle(failedIcon(), QColor(0x7A, 0x80, 0x8A));

    m_hint->setObjectName(QStringLiteral("PlaylistDropHint"));
    m_hint->setWordWrap(true);
    m_hint->setAlignment(Qt::AlignCenter);
    m_hint->setTextFormat(Qt::PlainText);

    connect(m_view, &PlaylistView::playRequested, this, &PlaylistPanel::playRequested);
    connect(m_view, &PlaylistView::removeRequested, this, &PlaylistPanel::removeRequested);
    connect(m_view, &PlaylistView::pathsDropped, this, &PlaylistPanel::pathsDropped);
    connect(m_view, &PlaylistView::droppedFromAnotherApp, this, &PlaylistPanel::droppedFromAnotherApp);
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

QList<QWidget *> PlaylistPanel::tabOrder() const
{
    return {m_view, m_add, m_addFolder, m_clear, m_close};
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
    // Two lines, and a "·" never starts one: it is glued to the word before
    // it (a no-break space), wherever the panel's width wraps the text.
    m_hint->setText(n == 0 ? tr("Drop files or folders here")
                           : tr("Drop files or folders here to add\nDouble-click plays\u00A0· Drag to reorder\n"
                                "Right-click or Delete removes"));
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
    if (!event->source())
        emit droppedFromAnotherApp();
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
