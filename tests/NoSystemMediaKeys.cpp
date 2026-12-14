// Linked into each test program that makes the player's window (but
// tst_media_keys, which tests the system's own controls on purpose): from
// the program's start, the system's media controls are a stand-in that does
// nothing (ui/MediaKeys.h). A test window that plays would otherwise take
// the computer's media keys and show its files in the system's media panel
// (Windows' volume pop-up, the Mac's Now Playing, MPRIS on a Linux desktop)
// while the tests run on the owner's PC or Mac. A test that wants a stand-in
// of its own sets one (tst_window's FakeMediaControls.h).

#include "ui/MediaKeys.h"

#include <QtGlobal>

#include <memory>

namespace {

class NoSystemMediaKeys : public mediakeys::Backend
{
public:
    void show(const mediakeys::NowPlaying &) override {}
};

void useNoSystemMediaKeys()
{
    mediakeys::setBackendFactoryForTests([](WId) { return std::make_unique<NoSystemMediaKeys>(); });
}

} // namespace

Q_CONSTRUCTOR_FUNCTION(useNoSystemMediaKeys)
