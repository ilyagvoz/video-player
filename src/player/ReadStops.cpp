#include "player/ReadStops.h"

#include "player/DiskLooks.h"
#include "player/EndPlace.h"

#include <QCoreApplication>
#include <QFile>
#include <QMetaMethod>
#include <QMetaObject>
#include <QPointer>

#include <algorithm>

namespace {

// A file that ends this close to its length has ended: the length of its
// sound, its picture and its header often differ by a little, and a skip into
// the last seconds of a film with few keyframes may end it. Played faster,
// that much longer: mpv gives its time a few tenths of a second late, by the
// clock, as the last sound plays out.
constexpr double kNearEndSeconds = 2.0;

// So has one that ends this many pictures short of it, where a picture
// stands for seconds (a slide show without sound): mpv's time is that of the
// start of the last picture, or of the one before it, if it ends the file as
// the last one comes (of a Matroska file it doesn't know for how long).
// Not after a skip: where it was asked to go is no picture's start, and
// mpv's time goes on from there to where it lands (a keyframe, or the end of
// a film whose disk stopped), which can be read as one picture that stood
// for all of it (endplace::Place::step). A film skipped to 0:09 as its disk
// stopped then went to its end, at 0:30, with no word.
constexpr double kNearEndPictures = 2.5;

// A skip has played on once the time is this far past where it went: mpv says
// that place too with nothing to show there.
constexpr double kPlayedOnSeconds = 0.05;

// The bytes left of a file whose disk stopped, as a part of what its time
// left would take at the file's own rate: less than all of it, as a film's
// end (its credits) can take fewer bytes.
constexpr double kBytesLeftPart = 0.25;

// And at least this part of the file: what follows a whole file's last frame
// (its index: a hundredth or two of a low-quality one) is less, and a whole
// file can state a length some seconds too long. A film stopped in its last
// few hundredths ends there, as if played. In a big one that would be
// minutes, and its index is no longer in step: never more than so many bytes.
constexpr double kLeastBytesLeft = 0.03;
constexpr double kMostBytesLeft = 32.0 * 1024 * 1024;

// A skip this near the end may land past the last keyframe: mpv reads on to
// the file's last byte for a picture to show, and finds none. On a busy
// computer it can say how far it has read on the way there, and the film ends
// with no newer word. It looked stopped by its disk, and was opened again at
// that place. As far back as the player looks for a last picture
// (kMaxDemuxerOffset in MpvPlayer.cpp).
constexpr double kLastKeyframeSeconds = 60.0;

// How much is read to see whether the disk gives data again: more than mpv
// holds between what it played last and where its read failed.
constexpr qint64 kTryBytes = 1024 * 1024;

bool canRead(const QString &path, qint64 from, double part)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
        return false;
    if (from < 0)
        from = qint64(part * double(file.size()));
    // (Read through a stream of the app's own, mpv's place can be past the
    // file's end by a little.)
    const qint64 start = std::clamp<qint64>(from, 0, std::max<qint64>(0, file.size() - 1));
    const qint64 wanted = std::min(kTryBytes, file.size() - start);
    return wanted > 0 && file.seek(start) && file.read(wanted).size() == wanted;
}

} // namespace

ReadStops::ReadStops(QObject *player)
    : QObject(player)
{
}

ReadStops *ReadStops::of(QObject *player)
{
    ReadStops *stops = player->findChild<ReadStops *>(QString(), Qt::FindDirectChildrenOnly);
    return stops ? stops : new ReadStops(player);
}

ReadStops::End ReadStops::howItEnded(double endedAt, double length, const std::optional<endplace::Place> &place,
                                     bool skipped)
{
    const double nearEnd = place ? std::max(kNearEndSeconds * std::max(1.0, place->speed),
                                            skipped ? 0.0 : kNearEndPictures * place->step)
                                 : kNearEndSeconds;
    if (length <= 0 || length - endedAt <= nearEnd)
        return End::Whole;
    if (!place || place->readTo < 0 || place->size <= 0)
        return End::Unsure;
    const double timeLeft = (length - std::max(0.0, endedAt)) / length;
    const double size = double(place->size);
    const double bytesLeft = size - double(place->readTo);
    if (bytesLeft <= std::max(timeLeft * kBytesLeftPart * size, std::min(kLeastBytesLeft * size, kMostBytesLeft)))
        return End::Whole;
    return skipped && length - endedAt <= kLastKeyframeSeconds ? End::Unsure : End::Stopped;
}

void ReadStops::playedAt(double seconds, double skippedTo, double length)
{
    if (seconds > skippedTo + kPlayedOnSeconds && seconds < length - kNearEndSeconds)
        m_skipOpen = false;
}

bool ReadStops::isHeard() const
{
    return isSignalConnected(QMetaMethod::fromSignal(&ReadStops::stopped));
}

void ReadStops::takeAsEnd()
{
    m_takenAsEnd = true;
    emit endTaken();
    m_takenAsEnd = false;
}

void ReadStops::tryLater(QObject *receiver, const QString &path, qint64 from, double part,
                         std::function<void(bool)> done)
{
    // Counted until it ends: the app's end doesn't wait for it (DiskLooks.h).
    disklooks::start(disklooks::kStoppedReadName, [target = QPointer<QObject>(receiver), path, from, part,
                                                   done = std::move(done)]() mutable {
        const bool reads = canRead(path, from, part);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [target = std::move(target), done = std::move(done), reads] {
            if (target)
                done(reads);
        }, Qt::QueuedConnection);
    });
}
