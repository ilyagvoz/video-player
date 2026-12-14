#pragma once

#include <QList>
#include <QString>

/// The syncs to disk the test program makes (fsync, fdatasync), for the
/// window tests: a sync waits until the disk has written everything else
/// pending on it, and on a disk busy with other programs, as GitHub's
/// runners are while the tests start, that is a tenth of a second or more
/// each (OwnSettings.h). One made on the window's thread freezes the window
/// as long. The calls are defined in the test program, in front of the C
/// library's own, as SlowDrive.h does (Linux with glibc only; available()
/// is false elsewhere): the app's code isn't changed for it.
namespace disksyncs {

struct Sync
{
    QString file;      // the file synced, as it was named then
    double ms = 0;     // how long the sync took
};

/// True where the syncs are seen (Linux, glibc): a sync made by Qt, through
/// the C library, is recorded.
bool available();

/// From now on, records the syncs made on the program's main thread (the
/// window's), and forgets those before.
void start();
/// Stops recording; returns what was recorded since start().
QList<Sync> stop();

} // namespace disksyncs
