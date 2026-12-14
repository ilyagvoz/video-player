#include "ui/MediaKeysSystem.h"

// A system with no media controls the app knows (Linux without Qt's D-Bus):
// the window's own keys still work while it has the keys.
namespace mediakeys {

std::unique_ptr<Backend> makeSystemBackend(WId)
{
    return {};
}

const char *systemName()
{
    return "none";
}

} // namespace mediakeys
