#include "player/ReadStops.h"

#include "player/DiskLooks.h"
#include "player/EndPlace.h"
#include "player/FileBytes.h"

#include <QCoreApplication>
#include <QFile>
#include <QMetaMethod>
#include <QMetaObject>
#include <QPointer>
#include <QtEndian>

#include <algorithm>
#include <cstring>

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
// the last one comes (of a Matroska file it doesn't know for how long). And
// one picture more after a skip: that shows the next picture from where it
// went, which is what counts until the time goes on (ReadStops::skipSent()).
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

// And at a time, where a read that fails is looked for. (In small reads a
// cover takes seconds from a network folder that takes its time over each.)
constexpr qint64 kReadBytes = 1024 * 1024;

// A song's cover is a few megabytes at most. More than this before the sound
// (a long film's index) isn't all read.
constexpr qint64 kMostBeforeSound = 16 * 1024 * 1024;

// A song has a handful of blocks or boxes before its sound. Bytes that are
// something else (a damaged file: zeros are blocks of no length) could go on
// for the whole file, four at a time.
constexpr int kMostHeads = 128;

bool canRead(const QString &path, qint64 from, double part)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
        return false;
    if (from < 0) {
        // (What comes before the sound is read each time it opens.)
        const qint64 sound = ReadStops::soundBegins(file);
        if (ReadStops::failsBeforeSound(file, sound))
            return false;
        from = sound + qint64(part * double(file.size() - sound));
    }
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
                                     bool skipped, bool again)
{
    const double left = length - endedAt;
    const double pictures = place ? (kNearEndPictures + (skipped ? 1.0 : 0.0)) * place->picture() : 0.0;
    if (length <= 0 || left <= kNearEndSeconds * std::max(1.0, place ? place->speed : 1.0) || (!skipped && left <= pictures))
        return End::Whole;
    if (!place || place->readTo < 0 || place->size <= 0)
        return End::Unsure;
    const double timeLeft = (length - std::max(0.0, endedAt)) / length;
    const double size = double(place->size);
    const double bytesLeft = size - double(place->readTo);
    if (bytesLeft <= std::max(timeLeft * kBytesLeftPart * size, std::min(kLeastBytesLeft * size, kMostBytesLeft)))
        return End::Whole;
    // (A slide show skipped to its last pictures looks the same whether it
    // ended or its disk stopped: the disk is asked there too.)
    // Not where mpv went again to the picture that showed: there is one there.
    return skipped && left <= std::max(again ? 0.0 : kLastKeyframeSeconds, pictures) ? End::Unsure : End::Stopped;
}

ReadStops::End ReadStops::howItEndedNow(double endedAt, double length, std::optional<endplace::Place> &place,
                                        bool skipped) const
{
    const End how = howItEnded(endedAt, length, place, skipped, wentAgain());
    if (how != End::Unsure || !wentAgain() || !place || place->readTo >= 0 || m_readBefore < 0)
        return how;
    std::optional<endplace::Place> before = place;
    before->readTo = m_readBefore;
    if (howItEnded(endedAt, length, before, skipped, true) != End::Stopped)
        return how;
    place = before;
    return End::Stopped;
}

void ReadStops::playedAt(double seconds, double skippedTo, double length)
{
    if (seconds > m_wentAgainAt.value_or(skippedTo) + kPlayedOnSeconds && seconds < length - kNearEndSeconds) {
        m_skipOpen = false;
        m_wentAgainAt.reset();
    }
}

void ReadStops::mpvGoesAgain(double at)
{
    if (!m_filtersChange || m_skipOpen)
        return;   // (a skip that is open went there already)
    m_skipOpen = true;
    m_wentAgainAt = at;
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

qint64 ReadStops::soundBegins(QFile &file)
{
    qint64 at = 0;
    qint64 got = 0;
    char head[27 + 255] = {};   // an Ogg page's is the longest
    const auto look = [&](int bytes) {
        got = file.seek(at) ? file.read(head, bytes) : 0;
        return got == bytes;
    };
    // Where the disk fails is as far as anything gets; a file that is over
    // there, or that isn't what it began as, has no such place.
    const auto noFurther = [&] { return at + got < file.size() ? at : 0; };
    if (look(10))
        at = medialength::id3v2Bytes(reinterpret_cast<const uchar *>(head));
    if (!look(8))
        return noFurther();
    if (memcmp(head, "fLaC", 4) == 0) {
        at += 4;
        for (int blocks = 0; blocks < kMostHeads; ++blocks) {
            if (!look(4))
                return noFurther();
            at += 4 + (qFromBigEndian<quint32>(head) & 0xffffff);
            if (head[0] & 0x80)
                return at;
        }
        return 0;
    }
    if (memcmp(head + 4, "ftyp", 4) == 0) {
        for (int boxes = 0; boxes < kMostHeads; ++boxes) {
            if (!look(8))
                return noFurther();
            if (memcmp(head + 4, "mdat", 4) == 0)
                return at;
            const quint32 size = qFromBigEndian<quint32>(head);
            if (size < 8)
                return 0;
            at += size;
        }
        return 0;
    }
    if (memcmp(head, "OggS", 4) == 0) {
        // Its cover fills many pages, of 4 to 64 KB each, on which no sound
        // ends.
        while (at < kMostBeforeSound) {
            if (!look(sizeof head) && got < 27 + uchar(head[26]))
                return noFurther();
            if (memcmp(head, "OggS", 4) != 0)
                return 0;
            if (qFromLittleEndian<qint64>(head + 6) > 0)
                return at;
            const int parts = uchar(head[26]);
            at += 27 + parts;
            for (int i = 0; i < parts; ++i)
                at += uchar(head[27 + i]);
        }
        return 0;
    }
    return at;
}

bool ReadStops::failsToRead(QFile &file, qint64 from, qint64 bytes)
{
    QByteArray some(int(std::min(bytes, kReadBytes)), Qt::Uninitialized);
    if (!file.seek(from))
        return false;
    // A read that got some of it gives that; the next one fails.
    while (bytes > 0) {
        const qint64 got = file.read(some.data(), std::min<qint64>(bytes, some.size()));
        if (got < 0)
            return true;
        if (got == 0)
            break;   // the file's end
        bytes -= got;
    }
    return false;
}

bool ReadStops::failsInIndexAfter(QFile &file, qint64 sound)
{
    qint64 at = sound;
    for (int boxes = 0; boxes < kMostHeads && at < file.size(); ++boxes) {
        char head[16] = {};
        const qint64 got = file.seek(at) ? file.read(head, sizeof head) : 0;
        if (got < 8)
            return at + std::max<qint64>(got, 0) < file.size();
        if (boxes == 0 && memcmp(head + 4, "mdat", 4) != 0)
            return false;
        qint64 size = qFromBigEndian<quint32>(head);
        if (memcmp(head + 4, "moov", 4) == 0)
            return failsToRead(file, at, std::min(size, kMostBeforeSound));
        if (size == 1 && got == sizeof head)
            size = qFromBigEndian<qint64>(head + 8);
        if (size < 8 || size > file.size() - at)
            return false;
        at += size;
    }
    return false;
}

bool ReadStops::failsBeforeSound(QFile &file, qint64 sound)
{
    return failsToRead(file, 0, std::min(sound, kMostBeforeSound));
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
