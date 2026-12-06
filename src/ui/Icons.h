#pragma once

#include <QIcon>
#include <QStyle>

/// A control icon from the app's resources (":/icons/<name>.png" and its
/// "@2x" twin, see docs/design.md), or `fallback` from the platform style if
/// the resource is missing.
QIcon vpIcon(const QString &name, QStyle::StandardPixmap fallback = QStyle::SP_CustomBase);
