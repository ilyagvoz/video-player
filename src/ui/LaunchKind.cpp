// LaunchKind.h off macOS: nobody tells how the app was launched.
#include "LaunchKind.h"

#include <QMetaObject>
#include <QObject>

namespace launchkind {

void whenLaunched(QObject *context, std::function<void(bool toOpenFiles)> done)
{
    QMetaObject::invokeMethod(context, [done] { done(true); }, Qt::QueuedConnection);
}

} // namespace launchkind
