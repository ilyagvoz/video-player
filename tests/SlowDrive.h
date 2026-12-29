#pragma once

#include <QString>

/// A drive that is slow to answer, as a network drive is (a share on busy
/// Wi-Fi, a NAS waking its disks), for the window tests: every look at a
/// path under one folder (stat, open, a folder listing, a link followed),
/// on any thread of the test program, waits first. The window's own code
/// isn't changed for it: the program's file calls are, by defining them in
/// the test program, in front of the C library's own (Linux with glibc
/// only; available() is false elsewhere). So a test of the window that
/// passes here passes against any version of the app.
namespace slowdrive {

/// True where the drive can be slowed (Linux, glibc), and it works: a look
/// made by Qt, through the C library, is seen.
bool available();

/// From now on each look under `folder` (an absolute path) waits `ms`.
void slowDown(const QString &folder, int ms);

/// From now on each look under `folder` waits until letGo(), or `maxMs`
/// at most: a look made on the thread that would let it go fails the test
/// (it takes `maxMs`) rather than hang it.
void hold(const QString &folder, int maxMs);
/// Lets the looks held go on, and those to come; and the closings
/// (holdClosing()).
void letGo();
/// Lets the looks under `folder` (inside the one held) go on, and those to
/// come there; the rest stay held. So a test chooses the order in which
/// looks at different files answer.
void letGo(const QString &folder);
/// Waits (without running the event loop) until a look under the folder
/// is held. True if one was within `ms`.
bool waitUntilHeld(int ms = 10000);

/// The looks under the folder since slowDown() or hold(): in all, and on
/// the program's main thread (the window's).
int looks();
int looksOnMainThread();

/// From now on the closing of a file under `folder` (an absolute path),
/// as a network drive can take its time to answer it, waits until
/// letGo(), or `maxMs` at most: mpv closes a file it has played on a
/// thread of its own, after it stopped playing it and before it says that
/// it ended. Looks at paths go on, and so does a closing made on the
/// program's main thread (the window's, which lets it go). Apart from
/// hold() and slowDown(): either may be on as well.
void holdClosing(const QString &folder, int maxMs);
/// True while a closing under that folder waits.
bool closingHeld();

/// From now on a read of a file under `folder` (an absolute path) fails,
/// from byte `fromByte` of the file on, as those of a network drive that
/// dropped out or a disk that stopped answering do (EIO), until letGo() or
/// reset(); given `toByte`, only before that one, as at a bad place on a
/// disk. Looks at paths go on.
void failReads(const QString &folder, long long fromByte, long long toByte = -1);
/// The reads that failed so.
int readsFailed();

/// From now on a file under `folder` (an absolute path; or the file itself)
/// is read up to byte `atByte` as usual, and what comes from there on only
/// after `ms`, each time that it is read, as from a drive that can't keep up:
/// until letGo() or reset(). Looks at paths go on.
void stallReads(const QString &folder, long long atByte, int ms);
/// The reads that waited so.
int readsStalled();

/// Back to a normal drive.
void reset();

/// slowDown() or hold() for a scope: reset() at its end.
class Scope
{
public:
    Scope() = default;
    ~Scope() { reset(); }
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;
};

} // namespace slowdrive
