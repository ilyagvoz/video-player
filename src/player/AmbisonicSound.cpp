#include "AmbisonicSound.h"

#include "player/LocalStreams.h"
#include "player/SoundChoice.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QFile>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

namespace ambisonic {

namespace {

constexpr char kProtocol[] = "vpambi";

// The channel mapping family "unidentified channels" (RFC 7845 5.1.1.3):
// numbered, not named. FFmpeg's decoder reads its table as family 2's.
constexpr char kUnidentified = char(255);

// More channels than mpv takes (MP_NUM_CHANNELS): sixth order is 49.
constexpr int kMostChannels = 64;

// As loud as any source of the field can be with nothing clipped: one at
// the left is heard at its own level there, one in front at half in each.
constexpr double kField = 0.5;
// A sound in the middle of a stereo pair is made 3 dB quieter in each
// speaker, so this puts the pair beside the field at the level it was mixed
// for; and W alone, which has no sides, into both speakers.
constexpr double kPair = 0.7071;

quint32 bigEndian(const QByteArray &b, qsizetype at, int bytes)
{
    quint32 v = 0;
    for (int i = 0; i < bytes; ++i)
        v = v << 8 | quint8(b[at + i]);
    return v;
}

/// How much of each channel goes to the left and to the right.
struct Mix {
    QList<double> left, right;
};

// The mix of a track of `channels`: an ambisonic field of a whole order,
// (n + 1)² of them, and after it, where there are two more, a stereo pair
// (RFC 8486 3.1). None for any other number.
std::optional<Mix> mixOf(int channels)
{
    for (int side = 1; side * side <= channels; ++side) {
        const int field = side * side;
        if (channels != field && channels != field + 2)
            continue;
        Mix mix{QList<double>(channels, 0.0), QList<double>(channels, 0.0)};
        if (field == 1) {
            mix.left[0] = mix.right[0] = kPair;
        } else {
            // Channel 0 is W and channel 1 is Y, left less right (ACN order,
            // SN3D scale). The others say nothing of left and right.
            mix.left[0] = mix.right[0] = kField;
            mix.left[1] = kField;
            mix.right[1] = -kField;
        }
        if (channels > field) {
            mix.left[field] = kPair;
            mix.right[field + 1] = kPair;
        }
        return mix;
    }
    return std::nullopt;
}

// mpv's filter for a mix, or none if a side gets nothing.
QByteArray filterOf(const Mix &mix)
{
    const auto side = [](const QList<double> &parts) {
        QByteArray sum;
        for (int c = 0; c < parts.size(); ++c) {
            if (std::abs(parts[c]) < 0.00005)
                continue;
            if (parts[c] > 0 && !sum.isEmpty())
                sum += '+';
            sum += QByteArray::number(parts[c], 'f', 4) + "*c" + QByteArray::number(c);
        }
        return sum;
    };
    const QByteArray left = side(mix.left), right = side(mix.right);
    if (left.isEmpty() || right.isEmpty())
        return {};
    return "lavfi=[pan=stereo|c0=" + left + "|c1=" + right + ']';
}

// An Opus track, whose header's number of channels is at `channelsAt` of
// `setup` and whose mapping family is at `familyAt`, then its streams, how
// many of those are stereo, and the table or matrix. `projection`: its
// family 3 is read too. (An MP4's isn't: what writes one there, and in which
// byte order, isn't known.)
void addOpus(Sound &sound, const Setup &setup, qsizetype channelsAt, qsizetype familyAt, bool projection)
{
    const QByteArray &head = setup.bytes;
    if (head.size() < familyAt + 3)
        return;
    const int channels = quint8(head[channelsAt]);
    const int family = quint8(head[familyAt]);
    const int decoded = quint8(head[familyAt + 1]) + quint8(head[familyAt + 2]);
    const qsizetype table = familyAt + 3;
    std::optional<Mix> mix = mixOf(channels);
    if (!mix || channels > kMostChannels)
        return;
    QList<Edit> edits;
    if (family == 2) {
        if (head.size() < table + channels)
            return;
        edits = {{setup.at + familyAt, QByteArray(1, kUnidentified)}};
    } else if (family == 3 && projection) {
        // The channels are a mix of what its streams decode to: a matrix of
        // 16-bit numbers, a column for each decoded channel (RFC 8486 3.2).
        // FFmpeg gets those decoded channels, as they are, and the mix to
        // stereo takes in the matrix.
        if (decoded < 1 || decoded > kMostChannels || head.size() < table + 2 * channels * decoded)
            return;
        Mix whole{QList<double>(decoded, 0.0), QList<double>(decoded, 0.0)};
        for (int d = 0; d < decoded; ++d) {
            for (int c = 0; c < channels; ++c) {
                const qsizetype at = table + 2 * (d * channels + c);
                const double part = qint16(quint16(quint8(head[at]) | quint8(head[at + 1]) << 8)) / 32768.0;
                whole.left[d] += mix->left[c] * part;
                whole.right[d] += mix->right[c] * part;
            }
        }
        mix = whole;
        QByteArray inTurn;
        for (int d = 0; d < decoded; ++d)
            inTurn += char(d);
        edits = {{setup.at + channelsAt, QByteArray(1, char(decoded))},
                 {setup.at + familyAt, QByteArray(1, kUnidentified)},
                 {setup.at + table, inTurn}};
    } else {
        return;
    }
    const QByteArray filter = filterOf(*mix);
    if (filter.isEmpty())
        return;
    sound.edits += edits;
    sound.tracks.append(Track{setup.track, filter});
}

// The number of channels that an MP4's sound sample entry states, or 0.
int channelsOfEntry(const QByteArray &entry)
{
    if (entry.size() < 28)
        return 0;
    if (bigEndian(entry, 16, 2) != 2)
        return int(bigEndian(entry, 24, 2));
    return entry.size() < 52 ? 0 : int(bigEndian(entry, 48, 4));   // QuickTime's version 2
}

// Uncompressed sound whose sample entry holds Google's "SA3D" box: version
// 0; its kind, 0, and whether a stereo pair comes with it (the top bit); the
// order; the channels' order and scale, both 0; their number; and for each
// what it is. FFmpeg takes no other, and plays such a file as if the box
// weren't there.
void addPcm(Sound &sound, const Setup &setup)
{
    static const char *const kPcm[] = {"sowt", "twos", "lpcm", "in24", "in32", "fl32", "fl64", "ipcm", "fpcm", "raw "};
    const QByteArray &entry = setup.bytes;
    if (std::none_of(std::begin(kPcm), std::end(kPcm), [&](const char *format) { return entry.mid(4, 4) == format; }))
        return;
    const qsizetype box = entry.indexOf("SA3D");
    if (box < 4)
        return;
    const qsizetype body = box + 4;
    const qint64 size = qint64(bigEndian(entry, box - 4, 4)) - 8;
    if (size < 16 || size > entry.size() - body || entry[body] != 0 || (entry[body + 1] & 0x7f) != 0
        || bigEndian(entry, body + 6, 2) != 0)
        return;
    const quint32 channels = bigEndian(entry, body + 8, 4);
    if (channels < 1 || channels > quint32(kMostChannels) || size < 12 + 4 * qint64(channels)
        || int(channels) != channelsOfEntry(entry))
        return;
    const std::optional<Mix> mix = mixOf(int(channels));
    if (!mix)
        return;
    Mix asStored{QList<double>(channels, 0.0), QList<double>(channels, 0.0)};
    for (quint32 c = 0; c < channels; ++c) {
        const quint32 what = bigEndian(entry, body + 12 + 4 * c, 4);
        if (what >= channels)
            return;
        asStored.left[c] = mix->left[what];
        asStored.right[c] = mix->right[what];
    }
    const QByteArray filter = filterOf(asStored);
    if (filter.isEmpty())
        return;
    // Under a name that says "skip this", as may the box that names
    // speakers ("chan"), if there is one.
    sound.edits.append(Edit{setup.at + box, "free"});
    if (const qsizetype chan = entry.indexOf("chan"); chan >= 4)
        sound.edits.append(Edit{setup.at + chan, "free"});
    sound.tracks.append(Track{setup.track, filter});
}

// The checksum of an Ogg page (RFC 3533 6), whose own four bytes are 0.
quint32 oggChecksum(const QByteArray &page)
{
    quint32 crc = 0;
    for (const char byte : page) {
        crc ^= quint32(quint8(byte)) << 24;
        for (int bit = 0; bit < 8; ++bit)
            crc = crc & 0x80000000u ? crc << 1 ^ 0x04c11db7u : crc << 1;
    }
    return crc;
}

struct Stream {
    QFile file;
    QList<Edit> edits;
};

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    const qint64 at = s->file.pos();
    const qint64 n = s->file.read(buf, qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30)));
    if (n < 0)
        return -1;
    for (const Edit &edit : std::as_const(s->edits)) {
        // The part of it that this read holds.
        const qint64 from = std::max(at, edit.at);
        const qint64 to = std::min(at + n, edit.at + edit.bytes.size());
        if (from < to)
            std::memcpy(buf + (from - at), edit.bytes.constData() + (from - edit.at), size_t(to - from));
    }
    return n;
}

int64_t streamSeek(void *cookie, int64_t offset)
{
    auto *s = static_cast<Stream *>(cookie);
    if (offset < 0 || !s->file.seek(offset))
        return MPV_ERROR_GENERIC;
    return offset;
}

int64_t streamSize(void *cookie)
{
    return static_cast<Stream *>(cookie)->file.size();
}

void streamClose(void *cookie)
{
    delete static_cast<Stream *>(cookie);
}

// "vpambi://<place>-<bytes in hex>,.../<path>"
int streamOpen(void *, char *uri, mpv_stream_cb_info *info)
{
    const QByteArray prefix = QByteArray(kProtocol) + "://";
    const QByteArray url(uri);
    const qsizetype slash = url.indexOf('/', prefix.size());
    if (!url.startsWith(prefix) || slash < 0)
        return MPV_ERROR_LOADING_FAILED;
    auto *s = new Stream;
    const QList<QByteArray> edits = url.mid(prefix.size(), slash - prefix.size()).split(',');
    for (const QByteArray &edit : edits) {
        const qsizetype dash = edit.indexOf('-');
        s->edits.append(Edit{edit.left(dash).toLongLong(), QByteArray::fromHex(edit.mid(dash + 1))});
    }
    if (!localstreams::openToRead(s->file, QUrl::fromPercentEncoding(url.mid(slash + 1)))) {
        delete s;
        return MPV_ERROR_LOADING_FAILED;
    }
    info->cookie = s;
    info->read_fn = streamRead;
    info->seek_fn = streamSeek;
    info->size_fn = streamSize;
    info->close_fn = streamClose;
    return 0;
}

} // namespace

Sound soundOf(const QList<Setup> &setups)
{
    Sound sound;
    for (const Setup &setup : setups) {
        if (setup.bytes.startsWith("OpusHead")) {
            addOpus(sound, setup, 9, 18, true);
        } else if (setup.bytes.mid(4, 4) == "Opus") {
            // The same in a box of the sample entry, without its first word.
            if (const qsizetype box = setup.bytes.indexOf("dOps"); box >= 0)
                addOpus(sound, setup, box + 5, box + 14, false);
        } else {
            addPcm(sound, setup);
        }
    }
    return sound;
}

Sound soundOfOgg(QIODevice &file)
{
    // The first page holds the Opus header and nothing else (RFC 7845 3);
    // a second stream would start on the page after it.
    if (!file.seek(0))
        return {};
    const QByteArray head = file.read(4096);
    const qsizetype length = localstreams::oggPageLength(head, 0);
    if (length == 0 || length + 6 > head.size() || (quint8(head[length + 5]) & 0x02))
        return {};
    const qsizetype body = 27 + quint8(head[26]);
    Sound sound = soundOf({Setup{-1, body, head.mid(body, length - body)}});
    if (sound.isEmpty())
        return {};
    QByteArray page = head.left(length);
    for (const Edit &edit : std::as_const(sound.edits))
        page.replace(edit.at, edit.bytes.size(), edit.bytes);
    page.replace(22, 4, QByteArray(4, '\0'));
    const quint32 crc = oggChecksum(page);
    QByteArray sum;
    for (int i = 0; i < 4; ++i)
        sum += char(crc >> (8 * i) & 0xff);
    sound.edits.append(Edit{22, sum});
    return sound;
}

QByteArray filterFor(const Sound &sound, const QVariantList &tracks, qint64 *id)
{
    const QVariantMap chosen = soundchoice::chosen(tracks);
    if (chosen.isEmpty())
        return {};
    const qint64 number = chosen.value(QStringLiteral("src-id")).toLongLong();
    for (const Track &track : sound.tracks) {
        if (track.track == -1 || track.track == number) {
            *id = chosen.value(QStringLiteral("id")).toLongLong();
            return track.filter;
        }
    }
    return {};
}

bool registerProtocol(mpv_handle *mpv)
{
    return mpv_stream_cb_add_ro(mpv, kProtocol, nullptr, streamOpen) >= 0;
}

QString streamUrl(const QString &path, const Sound &sound)
{
    QByteArray edits;
    for (const Edit &edit : sound.edits) {
        if (!edits.isEmpty())
            edits += ',';
        edits += QByteArray::number(edit.at) + '-' + edit.bytes.toHex();
    }
    return QString::fromLatin1(QByteArray(kProtocol) + "://" + edits + '/' + QUrl::toPercentEncoding(path));
}

} // namespace ambisonic
