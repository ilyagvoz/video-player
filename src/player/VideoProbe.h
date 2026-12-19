#pragma once

#include <QSize>
#include <QString>

#include <functional>

class QObject;

/// The size a video's picture shows at, read from its file's header before
/// mpv has opened it: the window can be fitted to the video before its
/// first picture shows (WindowSizer::showFittedTo(), fitAhead()), rather
/// than show it at the last video's size and then jump, black, to the new
/// one.
namespace videoprobe {

/// The picture's size as mpv shows it (turned by the file's rotation, its
/// pixels made square, the part its container says to show cut out; for a
/// VR video that opens in its flat view, the view's: docs/vr.md), or an
/// invalid size: not known within `timeoutMs` (a slow drive), a format
/// this doesn't read, no video, a file only in the cloud.
/// Reads Matroska and WebM files everywhere, and on macOS QuickTime and MP4
/// files too (AVFoundation). Never decodes. The read runs on a thread of its
/// own (DiskLooks.h) and may go on, unheeded, after the time is up.
QSize displaySize(const QString &path, int timeoutMs);

/// The same, without waiting: `done` gets the size on `context`'s thread,
/// once it is read (never, if `context` is gone by then).
void displaySizeLater(const QString &path, QObject *context, std::function<void(const QSize &)> done);

/// For tests: what both answer (nullptr puts the real one back).
void setForTest(std::function<QSize(const QString &)> displaySize);

} // namespace videoprobe
