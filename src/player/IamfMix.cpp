#include "IamfMix.h"

#include "player/LocalStreams.h"

#include <QFile>
#include <QFileInfo>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <optional>

namespace iamfmix {

namespace {

// Bounds on what a damaged or hostile file can make the reader do.
constexpr qint64 kMaxDescriptorBytes = 1 << 20;   // a raw file's descriptors, read at most
constexpr qint64 kMaxMoovBytes = 16 << 20;        // an MP4's movie box, read whole at most
constexpr int kMaxBoxes = 4096;                    // boxes looked at, in all
constexpr int kMaxObus = 1024;                     // descriptor OBUs looked at
constexpr double kMaxGainDb = 12.0;               // the most output gain given

// IAMF OBU types (IAMF 1.1, 3.2).
constexpr int kObuAudioElement = 1;
constexpr int kObuParameterBlock = 3;
constexpr int kObuSequenceHeader = 31;

// Reads the fields of IAMF descriptors: bytes, leb128 numbers (IAMF 1.1,
// 2.3.1: at most 8 bytes, 7 bits each, low ones first). Any read past the
// end leaves it failed, and every later read gives 0.
class Fields
{
public:
    Fields(const QByteArray &b, int from, int to) : m_b(b), m_at(from), m_end(qMin(to, int(b.size()))) {}

    bool ok() const { return m_ok; }
    int at() const { return m_at; }
    int left() const { return m_ok ? m_end - m_at : 0; }

    quint8 byte()
    {
        if (!m_ok || m_at >= m_end) {
            m_ok = false;
            return 0;
        }
        return quint8(m_b[m_at++]);
    }

    quint64 leb()
    {
        quint64 v = 0;
        for (int i = 0; i < 8; ++i) {
            const quint8 b = byte();
            v |= quint64(b & 0x7F) << (7 * i);
            if (!(b & 0x80))
                return m_ok ? v : 0;
        }
        m_ok = false;   // more than 8 bytes
        return 0;
    }

    void skip(quint64 n)
    {
        if (!m_ok || n > quint64(m_end - m_at)) {
            m_ok = false;
            return;
        }
        m_at += int(n);
    }

private:
    const QByteArray &m_b;
    int m_at;
    int m_end;
    bool m_ok = true;
};

// A ParamDefinition (IAMF 1.1, 3.6.1): where the parameter's blocks come
// from, and how long each lasts; nothing of it is needed here.
void skipParamDefinition(Fields &f)
{
    f.leb();   // parameter_id
    f.leb();   // parameter_rate
    const bool mode = f.byte() >> 7;   // param_definition_mode, 7 bits reserved
    if (mode)
        return;
    f.leb();   // duration
    if (f.leb() == 0) {   // constant_subblock_duration
        const quint64 subblocks = f.leb();
        if (subblocks > quint64(f.left())) {   // each takes a byte at least
            f.skip(quint64(f.left()) + 1);     // fails
            return;
        }
        for (quint64 i = 0; i < subblocks && f.ok(); ++i)
            f.leb();   // subblock_duration
    }
}

// The channels of a loudspeaker layout (IAMF 1.1, 3.6.2,
// loudspeaker_layout) in the order its sub-streams carry them: the stereo
// pairs first (front, side, back, then the height pairs: front, back), then
// the centre, then the LFE (as the reference decoder, AOM's libiamf, reads
// them: iamf_layout.c, decoding_map; and as FFmpeg's reader names them). As
// FFmpeg names each channel. Empty for one the player doesn't join.
QStringList layoutChannels(int loudspeakerLayout)
{
    switch (loudspeakerLayout) {
    case 0: return {QStringLiteral("FC")};   // mono
    case 1: return {QStringLiteral("FL"), QStringLiteral("FR")};   // stereo
    case 2: return QStringLiteral("FL FR SL SR FC LFE").split(QLatin1Char(' '));   // 5.1
    case 3: return QStringLiteral("FL FR SL SR TFL TFR FC LFE").split(QLatin1Char(' '));   // 5.1.2
    case 4: return QStringLiteral("FL FR SL SR TFL TFR TBL TBR FC LFE").split(QLatin1Char(' '));   // 5.1.4
    case 5: return QStringLiteral("FL FR SL SR BL BR FC LFE").split(QLatin1Char(' '));   // 7.1
    case 6: return QStringLiteral("FL FR SL SR BL BR TFL TFR FC LFE").split(QLatin1Char(' '));   // 7.1.2
    case 7: return QStringLiteral("FL FR SL SR BL BR TFL TFR TBL TBR FC LFE").split(QLatin1Char(' '));   // 7.1.4
    case 8: return QStringLiteral("FL FR TFL TFR FC LFE").split(QLatin1Char(' '));   // 3.1.2
    default:
        // 9: binaural, one stereo sub-stream (it plays whole as it is);
        // 15: an "expanded" layout (IAMF 1.1: LFE alone, a pair, 9.1.6),
        // whose order the player doesn't take on trust.
        return {};
    }
}

// The base layer of an Audio Element OBU's payload (IAMF 1.1, 3.6), or
// nullopt where it isn't made of loudspeaker channels or can't be read.
// `element` counts as one either way, if its type is known (FFmpeg makes
// tracks of those alone).
std::optional<Layout> audioElement(Fields f, bool &known)
{
    known = false;
    f.leb();   // audio_element_id
    const int type = f.byte() >> 5;   // audio_element_type, 5 bits reserved
    if (!f.ok() || type > 1)
        return std::nullopt;   // a type FFmpeg ignores: no tracks
    known = true;
    if (type != 0)
        return std::nullopt;   // scene-based: ambisonics
    f.leb();   // codec_config_id
    const quint64 substreams = f.leb();
    if (!f.ok() || substreams == 0 || substreams > quint64(f.left()))
        return std::nullopt;
    for (quint64 i = 0; i < substreams; ++i)
        f.leb();   // audio_substream_id
    const quint64 parameters = f.leb();
    if (parameters > 2)
        return std::nullopt;
    for (quint64 i = 0; i < parameters && f.ok(); ++i) {
        const quint64 paramType = f.leb();
        if (paramType == 1) {          // demixing
            skipParamDefinition(f);
            f.skip(2);                 // default_demixing_info_parameter_data
        } else if (paramType == 2) {   // reconstruction gain
            skipParamDefinition(f);
        } else if (paramType == 0) {   // mix gain: not in an audio element
            return std::nullopt;
        } else {
            f.skip(f.leb());   // param_definition_size, then that
        }
    }
    // ScalableChannelLayoutConfig: the first layer alone.
    const int layers = f.byte() >> 5;
    const quint8 flags = f.byte();
    const int loudspeakerLayout = flags >> 4;
    const bool outputGain = (flags >> 3) & 1;
    Layout layout;
    layout.total = int(substreams);
    layout.substreams = f.byte();
    layout.coupled = f.byte();
    int gainFlags = 0;
    qint16 gain = 0;
    if (outputGain) {
        gainFlags = f.byte() >> 2;   // 6 bits, 2 reserved
        // Q7.8 dB, high byte first. Two reads, one statement each: the
        // operands of one expression are read in no set order (MSVC may
        // take the second first).
        const quint8 high = f.byte();
        const quint8 low = f.byte();
        gain = qint16(quint16(high << 8 | low));
    }
    if (!f.ok() || layers < 1 || layers > 6 || layout.substreams < 1 || layout.coupled > layout.substreams
        || quint64(layout.substreams) > substreams || (layers == 1 && quint64(layout.substreams) != substreams))
        return std::nullopt;
    const QStringList channels = layoutChannels(loudspeakerLayout);
    if (channels.size() != layout.substreams + layout.coupled)
        return std::nullopt;
    // The coupled sub-streams carry the pairs, in turn; the others one
    // channel each: the centre, the LFE, then any left, in turn.
    QStringList pairs, singles;
    int i = 0;
    for (; i + 1 < channels.size() && pairs.size() < 2 * layout.coupled; i += 2) {
        if (channels[i] == QLatin1String("FC"))
            break;
        pairs << channels[i] << channels[i + 1];
    }
    if (pairs.size() != 2 * layout.coupled)
        return std::nullopt;
    const QStringList rest = channels.mid(i);
    for (const char *special : {"FC", "LFE"}) {
        if (rest.contains(QLatin1String(special)))
            singles << QLatin1String(special);
    }
    for (const QString &c : rest) {
        if (!singles.contains(c))
            singles << c;
    }
    layout.channels = pairs + singles;
    // Only a scalable element (two layers or more) takes an output gain:
    // the IAMF spec's Gain module is for scalable channel audio alone, and
    // a single-layer element SHALL NOT carry one (IAMF 1.1, Profiles:
    // "When num_layers = 1 ... Both output_gain_is_present_flag and
    // recon_gain_is_present_flag SHALL be set to 0"). AOM's libiamf ignores
    // it there too: its demixer, which applies the gain, opens only with
    // two layers or more (iamf_element_reconstructor.c).
    if (gain != 0 && layers > 1) {
        // The flags' channels, from the top bit: L, R, Ls, Rs, Ltf, Rtf, as
        // the reference decoder names them for each layout
        // (iamf_element_reconstructor.c, _get_output_gain_channel): L and R
        // the front pair of the layouts that have no surround pair (mono's
        // L the centre), Ls and Rs the 5-channel layouts' surround pair, Ltf
        // and Rtf the top front pair. A flag for a channel the layout lacks
        // is passed over.
        const bool fiveSurround = loudspeakerLayout >= 2 && loudspeakerLayout <= 4;
        const bool frontPair = loudspeakerLayout <= 1 || loudspeakerLayout == 8;
        const char *const flagged[6] = {
            loudspeakerLayout == 0 ? "FC" : (frontPair ? "FL" : nullptr),
            frontPair ? "FR" : nullptr,
            fiveSurround ? "SL" : nullptr,
            fiveSurround ? "SR" : nullptr,
            "TFL",
            "TFR",
        };
        QStringList gained;
        for (int bit = 0; bit < 6; ++bit) {
            if ((gainFlags >> (5 - bit)) & 1 && flagged[bit] && layout.channels.contains(QLatin1String(flagged[bit])))
                gained << QLatin1String(flagged[bit]);
        }
        if (!gained.isEmpty()) {
            for (const QString &c : std::as_const(layout.channels)) {
                if (gained.contains(c))
                    layout.gainChannels << c;
            }
            // A damaged or hostile file could ask for up to +128 dB: past
            // what any mix of the further layers takes back, and a test
            // tone at a low volume would play at full scale. At most
            // kMaxGainDb, which keeps every real file's (AOM's test files:
            // 1.4 dB).
            layout.gainDb = qMin(gain / 256.0, kMaxGainDb);
        }
    }
    return layout;
}

QByteArray readSome(QIODevice &file, qint64 at, qint64 len)
{
    if (at < 0 || len <= 0 || !file.seek(at))
        return {};
    return file.read(len);
}

quint64 bigEndian(const QByteArray &b, int at, int bytes)
{
    quint64 v = 0;
    for (int i = 0; i < bytes; ++i)
        v = v << 8 | quint8(b[at + i]);
    return v;
}

struct Box {
    QByteArray type;
    qint64 body = 0;   // where what follows its header starts
    qint64 end = 0;    // one past it
};

// The box at `at` in `b`, inside [.., limit); nullopt where it can't be read.
std::optional<Box> boxIn(const QByteArray &b, qint64 at, qint64 limit)
{
    limit = qMin<qint64>(limit, b.size());
    if (at < 0 || at + 8 > limit)
        return std::nullopt;
    quint64 size = bigEndian(b, int(at), 4);
    Box box;
    box.type = b.mid(int(at) + 4, 4);
    box.body = at + 8;
    if (size == 1) {
        if (at + 16 > limit)
            return std::nullopt;
        size = bigEndian(b, int(at) + 8, 8);
        box.body = at + 16;
    } else if (size == 0) {
        size = quint64(limit - at);
    }
    if (size < quint64(box.body - at) || size > quint64(limit - at))
        return std::nullopt;
    box.end = at + qint64(size);
    return box;
}

std::optional<Box> childIn(const QByteArray &b, qint64 from, qint64 to, const char *type, int &budget)
{
    for (qint64 at = from; budget-- > 0;) {
        const std::optional<Box> box = boxIn(b, at, to);
        if (!box)
            return std::nullopt;
        if (box->type == type)
            return box;
        at = box->end;
    }
    return std::nullopt;
}

// The descriptor OBUs in an MP4's movie box `moov`: the IAMF configuration
// box ("iacb") of the first sound track whose sample entry is "iamf" (IAMF
// 1.1, 6.2-6.3: configurationVersion, then configOBUs_size as leb128, then
// the OBUs).
QByteArray iacbOf(const QByteArray &moov)
{
    int budget = kMaxBoxes;
    const qint64 end = moov.size();
    for (qint64 at = 8; budget-- > 0;) {
        const std::optional<Box> trak = childIn(moov, at, end, "trak", budget);
        if (!trak)
            return {};
        at = trak->end;
        std::optional<Box> box = childIn(moov, trak->body, trak->end, "mdia", budget);
        if (box)
            box = childIn(moov, box->body, box->end, "minf", budget);
        if (box)
            box = childIn(moov, box->body, box->end, "stbl", budget);
        if (box)
            box = childIn(moov, box->body, box->end, "stsd", budget);
        // Version and flags, the number of entries, then the first entry.
        if (!box || box->end - box->body < 16)
            continue;
        const std::optional<Box> entry = boxIn(moov, box->body + 8, box->end);
        if (!entry || entry->type != "iamf")
            continue;
        // An AudioSampleEntry: 8 bytes of SampleEntry and 20 of its own
        // fields (version 0), then its boxes.
        const std::optional<Box> iacb = childIn(moov, entry->body + 28, entry->end, "iacb", budget);
        if (!iacb)
            return {};
        Fields f(moov, int(iacb->body), int(iacb->end));
        f.byte();   // configurationVersion
        const quint64 size = f.leb();
        if (!f.ok() || size > quint64(f.left()))
            return {};
        return moov.mid(f.at(), int(size));
    }
    return {};
}

// The movie box of an MP4 or QuickTime file, read whole: mpv has just read
// all of it as it opened the file.
QByteArray moovOf(QIODevice &file)
{
    const qint64 size = file.size();
    for (qint64 at = 0, boxes = 0; at + 8 <= size && boxes < kMaxBoxes; ++boxes) {
        const QByteArray head = readSome(file, at, 16);
        if (head.size() < 8)
            return {};
        quint64 boxSize = bigEndian(head, 0, 4);
        if (boxSize == 1 && head.size() == 16)
            boxSize = bigEndian(head, 8, 8);
        else if (boxSize == 0)
            boxSize = quint64(size - at);
        if (boxSize < 8 || boxSize > quint64(size - at))
            return {};
        if (head.mid(4, 4) == "moov") {
            if (boxSize > quint64(kMaxMoovBytes))
                return {};
            const QByteArray moov = readSome(file, at, qint64(boxSize));
            return moov.size() == qint64(boxSize) ? moov : QByteArray();
        }
        at += qint64(boxSize);
    }
    return {};
}

// The channels in FFmpeg's own order (its channel layout bits): a layout
// named with its channels in any other order is a "custom" one, which mpv
// can't take ("could not use filter output", and no sound at all).
QString nativeLayout(QStringList channels)
{
    static const QStringList kOrder = QStringLiteral("FL FR FC LFE BL BR FLC FRC BC SL SR TC TFL TFC TFR TBL TBC TBR")
                                          .split(QLatin1Char(' '));
    std::sort(channels.begin(), channels.end(),
              [](const QString &a, const QString &b) { return kOrder.indexOf(a) < kOrder.indexOf(b); });
    return channels.join(QLatin1Char('+'));
}

bool isSoundTrack(const QVariantMap &track)
{
    return track.value(QStringLiteral("type")).toString() == QLatin1String("audio")
           && !track.value(QStringLiteral("external")).toBool();
}

} // namespace

Layout layoutOfDescriptors(const QByteArray &obus)
{
    std::optional<Layout> layout;
    int elements = 0;
    bool started = false;
    for (int at = 0, n = 0; at < obus.size() && n < kMaxObus; ++n) {
        Fields head(obus, at, int(obus.size()));
        const quint8 first = head.byte();
        const int type = first >> 3;
        const bool redundant = (first >> 2) & 1;
        const bool trimming = (first >> 1) & 1;
        const bool extension = first & 1;
        const quint64 size = head.leb();
        if (!head.ok() || size > quint64(head.left()))
            break;
        const int end = head.at() + int(size);
        if (!started) {
            // Every IAMF sequence opens with its header: "iamf", then the
            // profiles.
            if (type != kObuSequenceHeader || obus.mid(head.at(), 4) != "iamf")
                return {};
            started = true;
        } else if (type == kObuSequenceHeader || (type >= kObuParameterBlock && type < kObuSequenceHeader)) {
            break;   // the descriptors end where the sound starts
        }
        if (type == kObuAudioElement && !redundant) {
            Fields f(obus, head.at(), end);
            if (trimming) {
                f.leb();
                f.leb();
            }
            if (extension)
                f.skip(f.leb());
            bool known = false;
            const std::optional<Layout> element = audioElement(f, known);
            if (known && ++elements == 1)
                layout = element;
        }
        at = end;
    }
    // A layout of one sub-stream plays whole as it is; more than one audio
    // element are mixed as the file's mix presentation says, which the
    // player doesn't do.
    if (elements != 1 || !layout || layout->substreams < 2)
        return {};
    return *layout;
}

Layout layoutOf(QIODevice &file)
{
    const QByteArray head = readSome(file, 0, 16);
    if (head.size() < 8)
        return {};
    // Raw IAMF: the sequence header OBU first (its type, 31, in the top 5
    // bits), then "iamf" after its size.
    if ((quint8(head[0]) >> 3) == kObuSequenceHeader && head.contains("iamf"))
        return layoutOfDescriptors(readSome(file, 0, qMin(file.size(), kMaxDescriptorBytes)));
    const QByteArray obus = iacbOf(moovOf(file));
    return obus.isEmpty() ? Layout() : layoutOfDescriptors(obus);
}

Layout layoutOfFile(const QString &path)
{
    QFile file;
    if (!localstreams::openToRead(file, path, true))
        return {};
    return layoutOf(file);
}

bool mayHoldIamf(const QString &path)
{
    static const char *const kSuffixes[] = {"iamf", "mp4", "m4a", "m4v", "mov", "qt", "3gp", "3g2"};
    const QString suffix = QFileInfo(path).suffix().toLower();
    for (const char *s : kSuffixes) {
        if (suffix == QLatin1String(s))
            return true;
    }
    return false;
}

bool hasSplitSound(const QVariantList &tracks)
{
    int sound = 0;
    bool dependent = false;
    for (const QVariant &t : tracks) {
        const QVariantMap track = t.toMap();
        if (!isSoundTrack(track))
            continue;
        ++sound;
        dependent = dependent || track.value(QStringLiteral("dependent")).toBool();
    }
    return sound >= 2 && dependent;
}

QString graphFor(const Layout &layout, const QVariantList &tracks)
{
    if (layout.isEmpty())
        return {};
    QList<QVariantMap> sound;
    for (const QVariant &t : tracks) {
        const QVariantMap track = t.toMap();
        if (isSoundTrack(track))
            sound << track;
    }
    // The sub-streams' tracks, in mpv's order, which is FFmpeg's: the
    // element's sub-streams in turn, one after another, the base layer's
    // first, then any further layer's. mpv 0.41 and later mark them
    // dependent, all of them in a raw file, all but the first in an MP4 (as
    // FFmpeg marks them there; the newer mpv of the Mac and Windows builds
    // marks the first too). So they are the run of consecutive sound
    // tracks, as many as the element's sub-streams, that holds every
    // dependent one, and whose first ones, the base layer's, have the
    // layout's channels (the coupled ones two, the rest one): there must be
    // exactly one such run. The further layers' tracks are in the run, as
    // mpv marks them dependent too, but not joined: their channels must be
    // demixed from the base layer's.
    int first = -1, last = -1;
    for (int i = 0; i < sound.size(); ++i) {
        if (sound[i].value(QStringLiteral("dependent")).toBool()) {
            if (first < 0)
                first = i;
            last = i;
        }
    }
    const int n = layout.substreams;
    const int run = qMax(n, layout.total);
    const auto fits = [&](int from) {
        if (from < 0 || from + run > sound.size())
            return false;
        if (first >= 0 && (from > first || from + run - 1 < last))
            return false;
        for (int i = 0; i < n; ++i) {
            bool ok = false;
            const int id = sound[from + i].value(QStringLiteral("id")).toInt(&ok);
            if (!ok || id < 1
                || sound[from + i].value(QStringLiteral("demux-channel-count")).toInt() != (i < layout.coupled ? 2 : 1))
                return false;
        }
        return true;
    };
    int from = -1;
    for (int i = 0; i + run <= sound.size(); ++i) {
        if (!fits(i))
            continue;
        if (from >= 0)
            return {};   // more than one: which is the sound isn't known
        from = i;
    }
    if (from < 0)
        return {};
    QString gains, inputs, map;
    int channel = 0;
    for (int i = 0; i < n; ++i) {
        const int count = i < layout.coupled ? 2 : 1;
        const QString track = QStringLiteral("[aid%1]").arg(sound[from + i].value(QStringLiteral("id")).toInt());
        // The output gain, where the sub-stream has a channel that takes
        // it: "volume" for all of it, in floating point; "pan" for one of a
        // pair, after a change to floating point, so neither clips.
        QList<bool> takes;
        for (int c = 0; c < count; ++c)
            takes << layout.gainChannels.contains(layout.channels[channel + c]);
        if (takes.contains(true)) {
            const QString label = QStringLiteral("[iamfgain%1]").arg(i);
            if (!takes.contains(false)) {
                gains += QStringLiteral("%1volume=volume=%2dB:precision=float%3;")
                             .arg(track, QString::number(layout.gainDb, 'g', 10), label);
            } else {
                const QString factor = QString::number(std::pow(10.0, layout.gainDb / 20.0), 'g', 10);
                gains += QStringLiteral("%1aformat=sample_fmts=fltp,pan=stereo|c0=%2c0|c1=%3c1%4;")
                             .arg(track, takes[0] ? factor + QLatin1Char('*') : QString(),
                                  takes[1] ? factor + QLatin1Char('*') : QString(), label);
            }
            inputs += label;
        } else {
            inputs += track;
        }
        for (int c = 0; c < count; ++c) {
            if (!map.isEmpty())
                map += QLatin1Char('|');
            map += QStringLiteral("%1.%2-%3").arg(i).arg(c).arg(layout.channels[channel++]);
        }
    }
    return QStringLiteral("%1%2join=inputs=%3:channel_layout=%4:map=%5[ao]")
        .arg(gains, inputs)
        .arg(n)
        .arg(nativeLayout(layout.channels), map);
}

} // namespace iamfmix
