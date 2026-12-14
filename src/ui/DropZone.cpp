#include "DropZone.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>

namespace {

constexpr int kMargin = 18;   // around the two halves
constexpr int kGap = 12;      // between them

} // namespace

DropZone::DropZone(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("DropZone"));
    // Drags and clicks go to the window underneath, which decides.
    setAttribute(Qt::WA_TransparentForMouseEvents);
    hide();
}

void DropZone::setSingle(bool single)
{
    if (single == m_single)
        return;
    m_single = single;
    m_choice = single ? Choice::Play : Choice::AddToPlaylist;
    update();
}

void DropZone::setSortsBySize(bool on)
{
    if (on == m_sortsBySize)
        return;
    m_sortsBySize = on;
    update();
}

QString DropZone::hint(Choice choice) const
{
    switch (choice) {
    case Choice::PlayNow:
        return tr("The playlist stays");
    case Choice::AddToPlaylist:
        // In size order, a file bigger than the one playing goes in above
        // it: "after the rest" would promise what doesn't happen.
        return m_sortsBySize ? tr("Sorted into the list by size") : tr("Plays after the rest");
    case Choice::Play:
        // The list has finished: what is dropped goes at its end and
        // plays at once, wherever it lands.
        return tr("The playlist has finished: this plays now");
    }
    return {};
}

DropZone::Choice DropZone::choiceAt(const QPoint &pos) const
{
    if (m_single)
        return Choice::Play;
    return pos.x() < width() / 2 ? Choice::PlayNow : Choice::AddToPlaylist;
}

void DropZone::setPointer(const QPoint &pos)
{
    const Choice choice = choiceAt(pos);
    if (choice == m_choice)
        return;
    m_choice = choice;
    update();
}

QRect DropZone::halfRect(Choice choice) const
{
    const QRect inner = rect().adjusted(kMargin, kMargin, -kMargin, -kMargin);
    if (choice == Choice::Play)
        return inner;
    const int half = (inner.width() - kGap) / 2;
    if (choice == Choice::PlayNow)
        return QRect(inner.left(), inner.top(), half, inner.height());
    return QRect(inner.right() - half + 1, inner.top(), half, inner.height());
}

void DropZone::paintEvent(QPaintEvent * /*event*/)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), QColor(14, 15, 19, 190));   // dims the video

    const QColor accent(0xFF, 0x8A, 0x3D);
    QFont titleFont = font();
    titleFont.setPixelSize(std::max(14, std::min(22, height() / 14)));
    titleFont.setWeight(QFont::DemiBold);
    QFont hintFont = font();
    hintFont.setPixelSize(std::max(11, std::min(14, height() / 22)));

    const QList<Choice> choices = m_single ? QList<Choice>{Choice::Play}
                                           : QList<Choice>{Choice::PlayNow, Choice::AddToPlaylist};
    for (Choice choice : choices) {
        const QRectF r = QRectF(halfRect(choice)).adjusted(1, 1, -1, -1);
        const bool lit = choice == m_choice;
        QColor line = accent;
        line.setAlpha(lit ? 230 : 110);
        p.setPen(QPen(line, 2, Qt::DashLine));
        p.setBrush(lit ? QColor(255, 138, 61, 46) : QColor(255, 255, 255, 10));
        p.drawRoundedRect(r, 14, 14);

        QString title;
        switch (choice) {
        case Choice::PlayNow:
            title = tr("Play now");
            break;
        case Choice::AddToPlaylist:
            title = tr("Add to playlist");
            break;
        case Choice::Play:
            title = tr("Play");
            break;
        }
        const QString hint = this->hint(choice);
        const QFontMetrics tm(titleFont);
        const QFontMetrics hm(hintFont);
        const int block = tm.height() + 6 + hm.height();
        const int top = int(r.center().y()) - block / 2;
        p.setFont(titleFont);
        p.setPen(lit ? QColor(0xFF, 0xFF, 0xFF) : QColor(0xEC, 0xEC, 0xEC, 200));
        p.drawText(QRectF(r.left() + 8, top, r.width() - 16, tm.height()), Qt::AlignCenter,
                   tm.elidedText(title, Qt::ElideRight, int(r.width()) - 16));
        p.setFont(hintFont);
        p.setPen(QColor(0x9A, 0xA0, 0xAA));
        p.drawText(QRectF(r.left() + 8, top + tm.height() + 6, r.width() - 16, hm.height()), Qt::AlignCenter,
                   hm.elidedText(hint, Qt::ElideRight, int(r.width()) - 16));
    }
}
