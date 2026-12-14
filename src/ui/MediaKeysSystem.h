#pragma once

// The system's own media controls, one file per system (MediaKeys.h):
//   MediaKeysWindows.cpp, MediaKeysMac.mm, MediaKeysMpris.cpp (Linux with
//   Qt's D-Bus), MediaKeysNone.cpp (anything else).

#include "ui/MediaKeys.h"

namespace mediakeys {

/// This system's controls for `window`; empty if it has none or refused.
std::unique_ptr<Backend> makeSystemBackend(WId window);
/// Its name, for the log.
const char *systemName();

} // namespace mediakeys
