#pragma once

#include <functional>

class QObject;

/// How the app was launched (macOS): to open files (Finder, "Open With", a
/// drop on the Dock icon), or plainly (the Dock, Launchpad).
namespace launchkind {

/// Calls `done` once macOS has finished launching the app: `toOpenFiles`
/// is true if it was launched to open files, which then come as
/// QFileOpenEvents (soon after, if not already). If the launch had already
/// finished, or this isn't macOS, `toOpenFiles` is true too: nobody can
/// tell any more, and files may still come. Nothing is called once
/// `context` is gone.
void whenLaunched(QObject *context, std::function<void(bool toOpenFiles)> done);

} // namespace launchkind
