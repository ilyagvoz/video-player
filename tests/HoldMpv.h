#pragma once

// For tests of what happens when mpv's reports come late, as on a busy
// computer: holds the test's thread until mpv plays a file, without reading
// mpv's reports meanwhile.

#include "player/MpvPlayer.h"

#include <QElapsedTimer>
#include <QString>
#include <QThread>

namespace holdmpv {

/// Holds this thread, without reading the player's reports, until mpv plays
/// `path`. Its "file loaded" and its new state (not idle, not at the end)
/// then wait unread together. mpv sends changes of its state only once all
/// its other reports are read, so the state comes after "file loaded"; on a
/// busy computer that can be some time after. True if mpv got there within
/// `ms`.
///
/// mpv starts playing only once the player has read its reports once: let
/// the event loop run after making the player, before the file is loaded.
inline bool untilPlaying(MpvPlayer &player, const QString &path, int ms = 10000)
{
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < ms) {
        // mpv knows the time from the moment it reports the file loaded;
        // the file's name first, so the time is not the last file's.
        if (player.getMpvProperty(QStringLiteral("path")).toString() == path
            && player.getMpvProperty(QStringLiteral("time-pos")).isValid())
            return true;
        QThread::msleep(2);
    }
    return false;
}

} // namespace holdmpv
