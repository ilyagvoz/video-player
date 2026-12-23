#pragma once

#include <QByteArray>
#include <QRandomGenerator>
#include <QtEndian>

#include <functional>

/// Stand-ins for copy-protected MP4 films and songs, made from the tests'
/// own clips: the sample descriptions such files have, and random bytes for
/// their pictures and sound. (No real one is here: none could be shared.)
namespace lockedclip {

inline QByteArray be32(quint32 v)
{
    QByteArray b(4, '\0');
    qToBigEndian(v, b.data());
    return b;
}

inline QByteArray box(const QByteArray &type, const QByteArray &body)
{
    return be32(quint32(8 + body.size())) + type + body;
}

/// `see`(type, body) for each box in `boxes`.
inline void eachBox(const QByteArray &boxes, const std::function<void(const QByteArray &, const QByteArray &)> &see)
{
    for (qsizetype at = 0; at + 8 <= boxes.size();) {
        const qsizetype size = qFromBigEndian<quint32>(boxes.constData() + at);
        if (size < 8 || size > boxes.size() - at)
            return;
        see(boxes.mid(at + 4, 4), boxes.mid(at + 8, size - 8));
        at += size;
    }
}

/// How a clip is locked.
struct Lock {
    /// A track's new sample description entries, from its kind ("vide",
    /// "soun") and the entry it has; the same entry: that track stays.
    std::function<QByteArray(const QByteArray &kind, const QByteArray &entry)> entries = {};
    QByteArray records = {};       ///< a box for each locked track's sample table
    QByteArray moreInMovie = {};   ///< boxes at the movie box's end
    QByteArray after = {};         ///< boxes at the file's end
    bool scramble = true;          ///< random bytes for the pictures and sound
    QByteArray inTracks = {};      ///< boxes at each track's end
};

/// The entry under another format's name, with `boxes` added.
inline QByteArray renamed(const QByteArray &entry, const QByteArray &format, const QByteArray &boxes = {})
{
    return box(format, entry.mid(8) + boxes);
}

/// The entry as a streaming service's: "encv" or "enca", with the boxes of
/// common encryption (ISO/IEC 23001-7).
inline QByteArray streaming(const QByteArray &kind, const QByteArray &entry, char encrypted = 1, char startValue = 8)
{
    const QByteArray tenc = box("tenc", QByteArray(6, '\0') + encrypted + startValue + QByteArray(16, 'k'));
    return renamed(entry, kind == "vide" ? "encv" : "enca",
                   box("sinf", box("frma", entry.mid(4, 4)) + box("schm", be32(0) + "cenc" + be32(0x10000))
                                   + box("schi", tenc)));
}

/// The entry as iTunes': its film's pictures or its sound.
inline QByteArray iTunes(const QByteArray &kind, const QByteArray &entry)
{
    return renamed(entry, kind == "vide" ? "drmi" : "drms");
}

/// Each sample's record of 8 bytes, for Lock::records.
inline QByteArray records()
{
    return box("saiz", be32(0) + '\x08' + be32(1));
}

/// `clip`, an MP4, locked. Its new movie box comes last, so that its
/// pictures and sound stay where its tables say.
inline QByteArray make(const QByteArray &clip, const Lock &lock)
{
    const std::function<QByteArray(const QByteArray &, const QByteArray &)> inside = [&](const QByteArray &boxes,
                                                                                          QByteArray kind) {
        QByteArray out;
        bool changed = false;
        eachBox(boxes, [&](const QByteArray &type, const QByteArray &body) {
            if (type == "hdlr" && kind.isEmpty())
                kind = body.mid(8, 4);
            if (type == "stsd") {
                const QByteArray entry = body.mid(8);
                const QByteArray now = lock.entries ? lock.entries(kind, entry) : entry;
                quint32 count = 0;
                eachBox(now, [&count](const QByteArray &, const QByteArray &) { ++count; });
                changed = now != entry;
                out += box(type, be32(0) + be32(count) + now);
            } else if (type == "trak" || type == "mdia" || type == "minf" || type == "stbl") {
                out += box(type, inside(body, type == "trak" ? QByteArray() : kind)
                                     + (type == "trak" ? lock.inTracks : QByteArray()));
            } else {
                out += box(type, body);
            }
        });
        return changed ? out + lock.records : out;
    };
    QByteArray out, movie;
    QRandomGenerator random(1);   // the same bytes each time
    eachBox(clip, [&](const QByteArray &type, QByteArray body) {
        if (type == "moov")
            movie = box("moov", inside(body, {}) + lock.moreInMovie);
        if (type == "mdat" && lock.scramble) {
            for (char &byte : body)
                byte = char(random.bounded(256));
        }
        out += box(type == "moov" ? "free" : type, body);
    });
    return out + movie + lock.after;
}

} // namespace lockedclip
