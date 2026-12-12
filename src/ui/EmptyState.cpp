#include "EmptyState.h"

#include "ui/Accessibility.h"

#include <QApplication>
#include <QFile>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

EmptyState::EmptyState(QWidget *parent)
    : QWidget(parent)
    , m_icon(new QLabel(this))
    , m_title(new QLabel(this))
    , m_text(new QLabel(this))
    , m_progress(new QProgressBar(this))
    , m_openFiles(new QPushButton(tr("Open files…"), this))
    , m_openFolder(new QPushButton(tr("Open folder…"), this))
{
    setObjectName(QStringLiteral("EmptyState"));

    QIcon appIcon(QStringLiteral(":/icons/app.png"));
    if (appIcon.isNull() || !QFile::exists(QStringLiteral(":/icons/app.png")))
        appIcon = QApplication::windowIcon();
    QPixmap pixmap = appIcon.pixmap(QSize(64, 64), devicePixelRatioF());
    if (!pixmap.isNull()) {
        // Slightly dimmed, so it doesn't compete with the text.
        QPixmap dimmed(pixmap.size());
        dimmed.setDevicePixelRatio(pixmap.devicePixelRatio());
        dimmed.fill(Qt::transparent);
        QPainter p(&dimmed);
        p.setOpacity(0.75);
        p.drawPixmap(0, 0, pixmap);
        p.end();
        m_icon->setPixmap(dimmed);
    }
    m_icon->setAlignment(Qt::AlignCenter);

    m_title->setObjectName(QStringLiteral("EmptyHintTitle"));
    m_title->setAlignment(Qt::AlignCenter);
    m_title->setTextFormat(Qt::PlainText);
    m_title->setWordWrap(true);
    m_text->setObjectName(QStringLiteral("EmptyHintText"));
    m_text->setAlignment(Qt::AlignCenter);
    m_text->setTextFormat(Qt::PlainText);
    m_text->setWordWrap(true);

    m_progress->setObjectName(QStringLiteral("EmptyProgress"));
    m_progress->setTextVisible(false);
    m_progress->setFixedHeight(4);
    m_progress->setMaximumWidth(320);
    m_progress->setAccessibleName(tr("Download"));

    for (QPushButton *button : {m_openFiles, m_openFolder}) {
        button->setObjectName(QStringLiteral("EmptyOpenButton"));
        access::makeKeyboardButton(button);
        button->setCursor(Qt::PointingHandCursor);
    }
    connect(m_openFiles, &QPushButton::clicked, this, &EmptyState::openFilesClicked);
    connect(m_openFolder, &QPushButton::clicked, this, &EmptyState::openFolderClicked);

    auto *buttons = new QHBoxLayout;
    buttons->setSpacing(10);
    buttons->addStretch(1);
    buttons->addWidget(m_openFiles);
    buttons->addWidget(m_openFolder);
    buttons->addStretch(1);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(10);
    layout->addStretch(1);
    layout->addWidget(m_icon);
    layout->addSpacing(4);
    layout->addWidget(m_title);
    layout->addWidget(m_text);
    layout->addSpacing(8);
    auto *bar = new QHBoxLayout;
    bar->addStretch(1);
    bar->addWidget(m_progress, 2);
    bar->addStretch(1);
    layout->addLayout(bar);
    layout->addLayout(buttons);
    layout->addStretch(1);

    showWelcome();
}

QList<QWidget *> EmptyState::tabOrder() const
{
    return {m_openFiles, m_openFolder};
}

void EmptyState::showWelcome()
{
    m_title->setText(tr("Drop videos or a folder here"));
    const QString open = QKeySequence(QKeySequence::Open).toString(QKeySequence::NativeText);
    const QString folder = QKeySequence(QStringLiteral("Ctrl+Shift+O")).toString(QKeySequence::NativeText);
    // In a narrow window the line wraps: the "·" stays at the end of the
    // first part (a no-break space before it), never at the start of a line.
    m_text->setText(tr("%1 to open files\u00A0· %2 for a folder").arg(open, folder));
    m_progress->hide();
    m_openFiles->show();
    m_openFolder->show();
}

void EmptyState::showNowPlaying(const QString &title, const QString &detail)
{
    m_title->setText(title);
    m_text->setText(detail);
    m_progress->hide();
    m_openFiles->hide();
    m_openFolder->hide();
}

void EmptyState::showFetching(const QString &title, const QString &detail, double fraction)
{
    m_title->setText(title);
    m_text->setText(detail);
    if (fraction < 0) {
        m_progress->setRange(0, 0);
    } else {
        m_progress->setRange(0, 1000);
        m_progress->setValue(std::clamp(int(std::lround(fraction * 1000)), 0, 1000));
    }
    m_progress->show();
    m_openFiles->hide();
    m_openFolder->hide();
}

void EmptyState::showStoppedList(const QString &title, const QString &detail, bool openButtons)
{
    m_title->setText(title);
    m_text->setText(detail);
    m_progress->hide();
    m_openFiles->setVisible(openButtons);
    m_openFolder->setVisible(openButtons);
}

void EmptyState::setDragHighlight(bool on)
{
    if (m_dragHighlight == on)
        return;
    m_dragHighlight = on;
    update();
}

void EmptyState::paintEvent(QPaintEvent *event)
{
    QWidget::paintEvent(event);
    if (!m_dragHighlight)
        return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QPen pen(QColor(0xFF, 0x8A, 0x3D, 200), 2, Qt::DashLine);
    p.setPen(pen);
    p.setBrush(QColor(255, 138, 61, 18));
    p.drawRoundedRect(QRectF(rect()).adjusted(14, 14, -14, -14), 14, 14);
}
