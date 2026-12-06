#include "Icons.h"

#include <QApplication>
#include <QFile>
#include <QPainter>
#include <QPixmap>

namespace {

/// The control icons are light on dark; Qt's own "disabled" version of a
/// white icon is still nearly white, so draw a faded copy instead.
QPixmap faded(const QPixmap &source)
{
    QPixmap out(source.size());
    out.setDevicePixelRatio(source.devicePixelRatio());
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setOpacity(0.32);
    p.drawPixmap(0, 0, source);
    return out;
}

void addBoth(QIcon &icon, const QString &file)
{
    const QPixmap pixmap(file);
    if (pixmap.isNull())
        return;
    icon.addPixmap(pixmap, QIcon::Normal);
    icon.addPixmap(faded(pixmap), QIcon::Disabled);
}

} // namespace

QIcon vpIcon(const QString &name, QStyle::StandardPixmap fallback)
{
    const QString base = QStringLiteral(":/icons/%1.png").arg(name);
    if (QFile::exists(base)) {
        // Qt 6.4 only picks up "@2x" files on its own when the screen is
        // already high-DPI at load time, so add both explicitly.
        QIcon icon;
        addBoth(icon, base);
        const QString hiDpi = QStringLiteral(":/icons/%1@2x.png").arg(name);
        if (QFile::exists(hiDpi))
            addBoth(icon, hiDpi);
        return icon;
    }
    if (fallback != QStyle::SP_CustomBase)
        return QApplication::style()->standardIcon(fallback);
    return QIcon();
}
