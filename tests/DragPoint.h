#pragma once

// dragPoint(pos): the position to build a test's QDragEnterEvent or
// QDragMoveEvent with, in the type that this Qt's constructor wants.
//
// Qt 6.12 added constructors that take a QPointF, and marked the QPoint
// ones as outdated (removed in Qt 6.16), so a QPoint there prints a
// -Wdeprecated-declarations warning. Qt before 6.12 has only the QPoint
// ones: Ubuntu's 6.4 in CI, and the 6.10 that the installers ship.

#include <QPoint>
#include <QPointF>
#include <QtGlobal>

#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
inline QPointF dragPoint(QPointF pos)
{
    return pos;
}
#else
inline QPoint dragPoint(QPointF pos)
{
    return pos.toPoint();
}
#endif
