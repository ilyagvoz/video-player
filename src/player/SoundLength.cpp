#include "SoundLength.h"

#include "player/FileBytes.h"
#include "player/MediaLength.h"

#include <QStringList>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

namespace soundlength {

namespace {

using medialength::FileBytes;
using GoOn = std::function<bool()>;

bool told(const GoOn &goOn)
{
    medialength::pauseForTests();
    return !goOn || goOn();
}

quint64 bigEndian(const uchar *p, int n)
{
    quint64 v = 0;
    for (int i = 0; i < n; ++i)
        v = v << 8 | p[i];
    return v;
}

quint64 littleEndian(const uchar *p, int n)
{
    quint64 v = 0;
    while (n-- > 0)
        v = v << 8 | p[n];
    return v;
}

bool is(const uchar *p, const char *id)
{
    return std::memcmp(p, id, 4) == 0;
}

// Where the file's own header starts: after its ID3v2 tags, which FFmpeg
// steps over before any reader.
qint64 afterTags(FileBytes &bytes, const GoOn &goOn)
{
    qint64 pos = 0;
    while (const uchar *h = bytes.at(pos, 10)) {
        const qint64 tag = medialength::id3v2Bytes(h);
        if (tag == 0 || !told(goOn))
            break;
        pos += tag;
    }
    return pos;
}

// Sound whose bytes last alike: `stated` of them from `from` on, `seconds`
// in all. `end` is where the header says the whole file ends: one that holds
// all of that is no cut file, whatever its sound's own size says.
std::optional<Count> evenRate(FileBytes &bytes, qint64 from, qint64 stated, double seconds,
                              qint64 end = std::numeric_limits<qint64>::max())
{
    if (stated <= 0 || !(seconds > 0) || !std::isfinite(seconds))
        return std::nullopt;
    const qint64 there = end <= bytes.size() ? stated : std::clamp<qint64>(bytes.size() - from, 0, stated);
    Count c;
    c.seconds = seconds * double(there) / double(stated);
    if (there < stated) {
        c.claimedSeconds = seconds;
        c.wholeBytes = from + stated;
    }
    return c;
}

// ---- WAV, AIFF, AU, DSF ----------------------------------------------------

// Chunks looked at before the sound's, at most (a damaged file).
constexpr int kMaxChunks = 256;

// A 32-bit size that its writer never filled in, or couldn't know: none, or
// about the most that fits (FFmpeg writes 0xFFFFFFFF to a pipe, SoX
// 0x7FFFF000, arecord as much as it might record).
bool neverFilledIn(quint64 size)
{
    return size == 0 || size >= 0xFFFF0000 || (size >= 0x7FFF0000 && size <= 0x80010000);
}

// Such a size, in a song made from that WAV: its writer took it as true.
bool sizeOfUnfilledWav(qint64 bytes)
{
    return bytes <= 0xFFFFFFFF && neverFilledIn(quint64(bytes));
}

std::optional<Count> countWav(FileBytes &bytes, const GoOn &goOn)
{
    qint64 pos = afterTags(bytes, goOn);
    const uchar *h = bytes.at(pos, 12);
    if (!h || !is(h, "RIFF") || !is(h + 8, "WAVE") || neverFilledIn(littleEndian(h + 4, 4)))
        return std::nullopt;
    const qint64 riffEnd = pos + 8 + qint64(littleEndian(h + 4, 4));
    pos += 12;
    int codec = 0, blockBytes = 0, blockSamples = 0;
    quint32 rate = 0, bytesPerSecond = 0, samples = 0;
    for (int i = 0; i < kMaxChunks; ++i) {
        h = bytes.at(pos, 8);
        if (!h || !told(goOn))
            return std::nullopt;
        const qint64 length = qint64(littleEndian(h + 4, 4));
        const qint64 body = pos + 8;
        if (is(h, "fmt ")) {
            h = length >= 16 ? bytes.at(body, 16) : nullptr;
            if (!h)
                return std::nullopt;
            codec = int(littleEndian(h, 2));
            rate = quint32(littleEndian(h + 4, 4));
            bytesPerSecond = quint32(littleEndian(h + 8, 4));
            blockBytes = int(littleEndian(h + 12, 2));
            // Microsoft and IMA ADPCM say how many samples a block holds;
            // the bytes a second that FFmpeg writes for them are wrong
            // (WavHeaderFix.h).
            if ((codec == 0x0002 || codec == 0x0011) && length >= 20) {
                if (const uchar *more = bytes.at(body + 18, 2))
                    blockSamples = int(littleEndian(more, 2));
            }
        } else if (is(h, "fact") && length >= 4) {
            if (const uchar *f = bytes.at(body, 4))
                samples = quint32(littleEndian(f, 4));
        } else if (is(h, "data")) {
            // (WavPack 3 keeps the WAV file's own header, sizes and all.)
            h = bytes.at(body, 4);
            if (rate == 0 || neverFilledIn(quint64(length)) || (h && is(h, "wvpk")))
                return std::nullopt;
            double seconds = 0;
            const bool pcm = codec == 0x0001 || codec == 0x0003;
            if (blockSamples > 0 && blockBytes > 0)
                seconds = double(length) / blockBytes * blockSamples / rate;
            else if (!pcm && samples > 0)
                seconds = double(samples) / rate;
            else if (bytesPerSecond > 0)
                seconds = double(length) / bytesPerSecond;
            return evenRate(bytes, body, length, seconds, riffEnd);
        }
        pos = body + length + (length & 1);
    }
    return std::nullopt;
}

std::optional<Count> countAiff(FileBytes &bytes, const GoOn &goOn)
{
    qint64 pos = afterTags(bytes, goOn);
    const uchar *h = bytes.at(pos, 12);
    if (!h || !is(h, "FORM") || !(is(h + 8, "AIFF") || is(h + 8, "AIFC")) || neverFilledIn(bigEndian(h + 4, 4)))
        return std::nullopt;
    const bool compressed = is(h + 8, "AIFC");
    const qint64 formEnd = pos + 8 + qint64(bigEndian(h + 4, 4));
    pos += 12;
    double seconds = 0;
    for (int i = 0; i < kMaxChunks; ++i) {
        h = bytes.at(pos, 8);
        if (!h || !told(goOn))
            return std::nullopt;
        const qint64 length = qint64(bigEndian(h + 4, 4));
        const qint64 body = pos + 8;
        if (is(h, "COMM")) {
            const int want = compressed ? 22 : 18;
            h = length >= want ? bytes.at(body, want) : nullptr;
            if (!h)
                return std::nullopt;
            // The rate is an 80-bit number: an exponent, then 64 bits.
            const int exponent = int(bigEndian(h + 8, 2) & 0x7FFF) - 16383;
            const double rate = std::ldexp(double(bigEndian(h + 10, 8)), exponent - 63);
            // Apple's IMA 4:1 counts packets of 64 samples; the others'
            // frames are one sample each. Not known here: nothing.
            int perFrame = 1;
            if (compressed) {
                static constexpr const char *kPlain[] = {"NONE", "sowt", "twos", "in24", "in32", "fl32", "FL32",
                                                         "fl64", "FL64", "alaw", "ALAW", "ulaw", "ULAW", "raw "};
                if (is(h + 18, "ima4"))
                    perFrame = 64;
                else if (std::none_of(std::begin(kPlain), std::end(kPlain), [&](const char *id) { return is(h + 18, id); }))
                    return std::nullopt;
            }
            if (rate >= 1)
                seconds = double(bigEndian(h + 2, 4)) * perFrame / rate;
        } else if (is(h, "SSND")) {
            h = bytes.at(body, 8);   // an offset, and a block size
            if (!h || neverFilledIn(quint64(length)))
                return std::nullopt;
            const qint64 skip = 8 + qint64(bigEndian(h, 4));
            return evenRate(bytes, body + skip, length - skip, seconds, formEnd);
        }
        pos = body + length + (length & 1);
    }
    return std::nullopt;
}

std::optional<Count> countAu(FileBytes &bytes)
{
    const uchar *h = bytes.at(0, 24);
    if (!h || !is(h, ".snd") || neverFilledIn(bigEndian(h + 8, 4)))
        return std::nullopt;
    // Bits a sample, by the encoding's number.
    static constexpr int kBits[] = {0, 8, 8, 16, 24, 32, 32, 64};
    const quint64 encoding = bigEndian(h + 12, 4);
    const int bits = encoding < std::size(kBits) ? kBits[encoding] : encoding == 27 ? 8 : 0;
    const double bytesPerSecond = double(bigEndian(h + 16, 4)) * double(bigEndian(h + 20, 4)) * bits / 8;
    const qint64 stated = qint64(bigEndian(h + 8, 4));
    return evenRate(bytes, qint64(bigEndian(h + 4, 4)), stated, bytesPerSecond > 0 ? stated / bytesPerSecond : 0);
}

std::optional<Count> countDsf(FileBytes &bytes)
{
    // Three chunks one after another, their sizes with their 12-byte
    // headers: "DSD ", "fmt " and "data".
    const uchar *h = bytes.at(0, 92);
    if (!h || !is(h, "DSD ") || !is(h + 28, "fmt ") || littleEndian(h + 32, 8) != 52 || !is(h + 80, "data"))
        return std::nullopt;
    const quint64 length = littleEndian(h + 84, 8);
    const quint64 rate = littleEndian(h + 56, 4);
    if (length <= 12 || length > quint64(1) << 48 || rate == 0)
        return std::nullopt;
    return evenRate(bytes, 92, qint64(length) - 12, double(littleEndian(h + 64, 8)) / double(rate));
}

// ---- APE, TTA: a table of the frames ----------------------------------------

// Frames read from a table, at most: a month of sound or more.
constexpr qint64 kMaxFrames = 1 << 20;
// The table's entries between two asks to go on (64 KB of them).
constexpr qint64 kAskEntries = 16 * 1024;

std::optional<Count> countApe(FileBytes &bytes, const GoOn &goOn)
{
    // As FFmpeg reads it (libavformat/ape.c).
    const qint64 start = afterTags(bytes, goOn);
    const uchar *h = bytes.at(start, 76);
    if (!h || !(is(h, "MAC ") || is(h, "MACF")))
        return std::nullopt;
    const auto u16 = [&](int at) { return qint64(littleEndian(h + at, 2)); };
    const auto u32 = [&](int at) { return qint64(littleEndian(h + at, 4)); };
    const qint64 version = u16(4);
    qint64 rate = 0, frames = 0, perFrame = 0, inLast = 0, table = 0, tableBytes = 0;
    qint64 dataEnd = -1;   // of the last frame, where the header says it
    if (version >= 3980) {
        const qint64 descriptor = u32(8), header = u32(12), wavHeader = u32(20);
        tableBytes = u32(16);
        const quint64 data = quint64(u32(24)) | quint64(u32(28)) << 32;
        if (descriptor < 52 || header < 24 || data > quint64(1) << 48)
            return std::nullopt;
        table = start + descriptor + header;
        dataEnd = table + tableBytes + wavHeader + qint64(data);
        h = bytes.at(start + descriptor, 24);
        if (!h)
            return std::nullopt;
        perFrame = u32(4);
        inLast = u32(8);
        frames = u32(12);
        rate = u32(20);
    } else {
        const qint64 compression = u16(6), flags = u16(8), wavHeader = u32(16);
        rate = u32(12);
        frames = u32(24);
        inLast = u32(28);
        int at = 32;
        if (flags & 4)   // its peak level
            at += 4;
        tableBytes = frames * 4;
        if (flags & 16) {   // how many entries its table has
            tableBytes = u32(at) * 4;
            at += 4;
        }
        if (!(flags & 32))   // the WAV file's own header, kept
            at += int(std::min<qint64>(wavHeader, 1 << 24));
        table = start + at;
        perFrame = version >= 3950                                       ? 73728 * 4
                   : version >= 3900 || (version >= 3800 && compression >= 4000) ? 73728
                                                                         : 9216;
    }
    if (rate == 0 || frames == 0 || frames > kMaxFrames || perFrame == 0 || inLast > perFrame || tableBytes < frames * 4)
        return std::nullopt;
    const double all = double((frames - 1) * perFrame + inLast) / double(rate);
    if (dataEnd >= 0 && dataEnd <= bytes.size())
        return Count{all, -1, -1, false};
    // The last frame that starts before the file's end, and where the next
    // one would.
    qint64 last = -1, lastStart = 0, next = dataEnd;
    for (qint64 i = 0; i < frames; ++i) {
        const uchar *e = bytes.at(table + i * 4, 4);
        if (!e || (i % kAskEntries == 0 && !told(goOn)))
            return std::nullopt;
        const qint64 at = start + qint64(littleEndian(e, 4));
        if (at < lastStart)
            return std::nullopt;   // damaged, or past the 4 GB its entries can say
        if (at >= bytes.size()) {
            next = at;
            break;
        }
        last = i;
        lastStart = at;
    }
    if (last == frames - 1 && dataEnd < 0)
        return Count{all, -1, -1, false};   // nothing says where the last frame ends
    if (last < 0 || next <= lastStart)
        return std::nullopt;
    const double part = double(bytes.size() - lastStart) / double(next - lastStart);
    const double inIt = double(last == frames - 1 ? inLast : perFrame) * std::min(part, 1.0);
    return Count{(double(last * perFrame) + inIt) / double(rate), all, dataEnd, false};
}

std::optional<Count> countTta(FileBytes &bytes, const GoOn &goOn)
{
    const qint64 start = afterTags(bytes, goOn);
    const uchar *h = bytes.at(start, 22);
    if (!h || !is(h, "TTA1"))
        return std::nullopt;
    const qint64 rate = qint64(littleEndian(h + 10, 4));
    const qint64 samples = qint64(littleEndian(h + 14, 4));
    const qint64 perFrame = rate * 256 / 245;
    if (perFrame == 0 || samples == 0)
        return std::nullopt;
    const qint64 frames = (samples + perFrame - 1) / perFrame;
    if (frames > kMaxFrames)
        return std::nullopt;
    const qint64 table = start + 22;
    qint64 end = table + frames * 4 + 4;   // its checksum
    qint64 there = 0;
    for (qint64 i = 0; i < frames; ++i) {
        const uchar *e = bytes.at(table + i * 4, 4);
        if (!e || (i % kAskEntries == 0 && !told(goOn)))
            return std::nullopt;
        end += qint64(littleEndian(e, 4));
        if (end <= bytes.size())
            there = std::min((i + 1) * perFrame, samples);
    }
    Count c{double(there) / double(rate), -1, -1, false};
    if (there < samples) {
        c.claimedSeconds = double(samples) / double(rate);
        c.wholeBytes = end;
    }
    return c;
}

// ---- FLAC, WavPack: the last frame's own number ------------------------------

// Where a stream's last whole frame ends, counted in samples.
struct Tail {
    qint64 samples = 0;   // where it ends; 0: no telling
    qint64 stated = 0;    // ... or where the frame after it, that isn't whole, says it does
};

// Looks for it in the last 64 KB, then in four times as much, and so on,
// back to `from` or kTailBytes: `find(data, n)` gets the file's last `n` bytes.
template<typename Find>
std::optional<Tail> fromTheEnd(FileBytes &bytes, qint64 from, const GoOn &goOn, Find find)
{
    for (qint64 look = FileBytes::kWindow; look <= kTailBytes; look *= 4) {
        const qint64 n = std::min(look, bytes.size() - from);
        const uchar *data = n > 0 && told(goOn) ? bytes.at(bytes.size() - n, n) : nullptr;
        if (!data)
            return std::nullopt;
        if (const std::optional<Tail> tail = find(data, n))
            return tail;
        if (n < look)
            break;
    }
    return std::nullopt;
}

// Songs joined end to end (one file copied after another) number their frames
// from the start again: the last one's number says neither how long the whole
// is nor that it is cut short. Looked at in kPlaces places from `from` on:
// `numberIn(data, n)` gives the first sample of a frame in those bytes, or -1.
// False if one is past `end`, or before one that came earlier.
constexpr int kPlaces = 16;
template<typename NumberIn>
bool oneStream(FileBytes &bytes, qint64 from, qint64 end, const GoOn &goOn, NumberIn numberIn)
{
    qint64 before = 0;
    for (int i = 0; i < kPlaces; ++i) {
        const qint64 at = from + (bytes.size() - from) / kPlaces * i;
        const qint64 n = std::min(FileBytes::kWindow, bytes.size() - at);
        const uchar *data = told(goOn) ? bytes.at(at, n) : nullptr;
        if (!data)
            return false;
        const qint64 number = numberIn(data, n);
        if (number < 0)
            continue;
        if (number > end || number < before)
            return false;
        before = number;
    }
    return true;
}

struct FlacFrame {
    bool variable = false;   // `number` counts samples, not frames
    qint64 number = 0;
    qint64 samples = 0;
    qint64 rate = 0;         // 0: as the stream's header says
    int bits = 0;            // of each sample; likewise
};

// The FLAC frame whose header is at `d` (RFC 9639, 9.1), of `have` bytes:
// its checksum has to be right.
std::optional<FlacFrame> flacFrame(const uchar *d, qint64 have)
{
    if (have < 6 || d[0] != 0xFF || (d[1] & 0xFE) != 0xF8)
        return std::nullopt;
    const int samples = d[2] >> 4, rate = d[2] & 15;
    if (samples == 0 || rate == 15 || (d[3] >> 4) > 10 || (d[3] & 1))
        return std::nullopt;
    FlacFrame f;
    f.variable = d[1] & 1;
    // Its number, written as UTF-8 writes a character (up to 36 bits).
    const int more = d[4] < 0x80 ? 0 : d[4] < 0xC0 ? -1 : d[4] < 0xE0 ? 1 : d[4] < 0xF0 ? 2
                     : d[4] < 0xF8 ? 3 : d[4] < 0xFC ? 4 : d[4] < 0xFE ? 5 : d[4] == 0xFE ? 6 : -1;
    const int after = 5 + more;
    const int sizeBytes = samples == 6 ? 1 : samples == 7 ? 2 : 0;
    const int rateBytes = rate == 12 ? 1 : rate == 13 || rate == 14 ? 2 : 0;
    const int length = after + sizeBytes + rateBytes;   // up to the checksum
    if (more < 0 || have < length + 1)
        return std::nullopt;
    f.number = more == 0 ? d[4] : d[4] & (0x3F >> more);
    for (int i = 5; i < after; ++i) {
        if ((d[i] & 0xC0) != 0x80)
            return std::nullopt;
        f.number = f.number << 6 | (d[i] & 0x3F);
    }
    f.samples = samples == 1 ? 192 : samples < 6 ? 576 << (samples - 2) : samples >= 8 ? 256 << (samples - 8)
                                                        : qint64(bigEndian(d + after, sizeBytes)) + 1;
    static constexpr int kRates[] = {0,     88200, 176400, 192000, 8000,  16000,
                                     22050, 24000, 32000,  44100,  48000, 96000};
    const qint64 written = qint64(bigEndian(d + after + sizeBytes, rateBytes));
    f.rate = rate < 12 ? kRates[rate] : rate == 12 ? written * 1000 : rate == 13 ? written : written * 10;
    static constexpr int kBits[] = {0, 8, 12, 0, 16, 20, 24, 32};
    f.bits = kBits[d[3] >> 1 & 7];
    uchar crc = 0;
    for (int i = 0; i < length; ++i) {
        crc ^= d[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = uchar(crc << 1 ^ (crc & 0x80 ? 0x07 : 0));
    }
    return crc == d[length] ? std::optional<FlacFrame>(f) : std::nullopt;
}

// A step of the checksum that ends each FLAC frame: 0 after a whole one.
quint16 flacCrc(quint16 crc, uchar byte)
{
    static const std::array<quint16, 256> table = [] {
        std::array<quint16, 256> t{};
        for (int i = 0; i < 256; ++i) {
            quint16 v = quint16(i << 8);
            for (int bit = 0; bit < 8; ++bit)
                v = quint16(v << 1 ^ (v & 0x8000 ? 0x8005 : 0));
            t[size_t(i)] = v;
        }
        return t;
    }();
    return quint16(crc << 8 ^ table[size_t(crc >> 8 ^ byte)]);
}

// Bytes checksummed in one look for a FLAC's last frame, at most: a few
// real frames at most; a file made up of nothing but frame headers would
// take hours.
constexpr qint64 kFlacChecked = 8 * kTailBytes;

std::optional<Count> countFlac(FileBytes &bytes, const GoOn &goOn)
{
    qint64 pos = afterTags(bytes, goOn);
    const uchar *h = bytes.at(pos, 42);
    if (!h || !is(h, "fLaC") || (h[4] & 0x7F) != 0)
        return std::nullopt;
    const qint64 least = qint64(bigEndian(h + 8, 2)), most = qint64(bigEndian(h + 10, 2));   // a frame's samples
    const quint64 packed = bigEndian(h + 18, 8);
    const qint64 rate = qint64(packed >> 44);
    qint64 total = qint64(packed & ((quint64(1) << 36) - 1));
    const int bits = int(packed >> 36 & 31) + 1;
    // Made in a pipe from a WAV whose size was never filled in: none stated.
    if (total > 0 && sizeOfUnfilledWav(total * (qint64(packed >> 41 & 7) + 1) * ((bits + 7) / 8)))
        total = 0;
    if (rate == 0)
        return std::nullopt;
    // Past its tags and pictures, to its first frame.
    pos += 4;
    bool last = false;
    for (int i = 0; i < kMaxChunks && !last; ++i) {
        h = bytes.at(pos, 4);
        if (!h || !told(goOn))
            return std::nullopt;
        last = h[0] & 0x80;
        pos += 4 + qint64(bigEndian(h + 1, 3));
    }
    const qint64 headerBytes = std::min<qint64>(16, bytes.size() - pos);
    h = last && headerBytes > 0 ? bytes.at(pos, headerBytes) : nullptr;
    const std::optional<FlacFrame> first = h ? flacFrame(h, headerBytes) : std::nullopt;
    // Frames numbered one by one are all of one size, but for the last. A
    // header that says otherwise (some encoders' early files): no telling.
    if (!first || (!first->variable && least != most))
        return std::nullopt;
    const auto startOf = [&](const FlacFrame &f) { return f.variable ? f.number : f.number * most; };

    qint64 checked = 0;
    const std::optional<Tail> tail = fromTheEnd(bytes, pos, goOn, [&](const uchar *d, qint64 n) -> std::optional<Tail> {
        std::vector<std::pair<qint64, FlacFrame>> headers;
        for (qint64 i = 0; i < n; ++i) {
            const void *sync = std::memchr(d + i, 0xFF, size_t(n - i));
            if (!sync)
                break;
            i = static_cast<const uchar *>(sync) - d;
            const std::optional<FlacFrame> f = flacFrame(d + i, n - i);
            if (f && f->variable == first->variable)
                headers.emplace_back(i, *f);
        }
        // The last one whose bytes, up to another's start or the file's
        // end, are a whole frame. (Sound can look like a header.)
        for (size_t k = headers.size(); k-- > 0;) {
            const auto &[at, f] = headers[k];
            quint16 crc = 0;
            qint64 i = at;
            for (size_t to = k + 1; to <= headers.size(); ++to) {
                const qint64 end = to < headers.size() ? headers[to].first : n;
                checked += end - i;
                if (checked > kFlacChecked)
                    return std::nullopt;
                for (; i < end; ++i)
                    crc = flacCrc(crc, d[i]);
                if (crc != 0)
                    continue;
                Tail found;
                // (Its rate changes part-way: its samples say no time. Or
                // its depth: FFmpeg stops there.)
                if ((f.rate != 0 && f.rate != rate) || (f.bits != 0 && f.bits != bits))
                    return found;
                found.samples = found.stated = startOf(f) + f.samples;
                if (to < headers.size() && startOf(headers[to].second) == found.samples)
                    found.stated += headers[to].second.samples;
                return found;
            }
            if (goOn && !goOn())
                return std::nullopt;
        }
        return std::nullopt;
    });
    if (!tail || tail->samples == 0)
        return std::nullopt;
    // (Two frames, one right after the other by their numbers: sound can look
    // like one header, hardly like two that fit.)
    const auto numberIn = [&](const uchar *d, qint64 n) -> qint64 {
        qint64 next = -1;
        for (qint64 i = 0; i < n; ++i) {
            const void *sync = std::memchr(d + i, 0xFF, size_t(n - i));
            if (!sync)
                break;
            i = static_cast<const uchar *>(sync) - d;
            const std::optional<FlacFrame> f = flacFrame(d + i, n - i);
            if (!f || f->variable != first->variable)
                continue;
            if (startOf(*f) == next)
                return next;
            next = startOf(*f) + f->samples;
        }
        return -1;
    };
    if ((total == 0 || tail->stated < total) && !oneStream(bytes, pos, tail->stated, goOn, numberIn))
        return std::nullopt;
    Count c;
    // From its first frame's place: one cut out of the middle of a song
    // keeps the frames' numbers, and mpv counts from the first.
    c.seconds = double(tail->samples - startOf(*first)) / double(rate);
    c.unstated = total == 0;
    if (total > 0 && tail->stated < total)
        c.claimedSeconds = double(total) / double(rate);
    return c.seconds > 0 ? std::optional<Count>(c) : std::nullopt;
}

struct WavPackBlock {
    qint64 bytes = 0;
    qint64 start = 0;     // its first sample
    qint64 samples = 0;
    qint64 total = -1;    // the stream's, or -1: not stated
    quint32 flags = 0;
};

// The WavPack block whose 32-byte header is at `d`.
std::optional<WavPackBlock> wavPackBlock(const uchar *d)
{
    const qint64 length = qint64(littleEndian(d + 4, 4));
    const quint64 version = littleEndian(d + 8, 2);
    if (!is(d, "wvpk") || length < 24 || length > 1 << 20 || version < 0x402 || version > 0x410)
        return std::nullopt;
    WavPackBlock b;
    b.bytes = 8 + length;
    b.start = qint64(littleEndian(d + 16, 4)) | qint64(d[10]) << 32;
    b.samples = qint64(littleEndian(d + 20, 4));
    if (const qint64 total = qint64(littleEndian(d + 12, 4)); total != 0 && total != 0xFFFFFFFF)
        b.total = total + (qint64(d[11]) << 32) - d[11];
    b.flags = quint32(littleEndian(d + 24, 4));
    return b;
}

std::optional<Count> countWavPack(FileBytes &bytes, const GoOn &goOn)
{
    const qint64 pos = afterTags(bytes, goOn);
    const uchar *h = bytes.at(pos, 32);
    std::optional<WavPackBlock> first = h ? wavPackBlock(h) : std::nullopt;
    // (As in countFlac(). Bits 0 and 1: a sample's bytes less one; 2: mono.)
    if (first && first->total > 0 && sizeOfUnfilledWav(first->total * ((first->flags & 3) + 1) * (first->flags & 4 ? 1 : 2)))
        first->total = -1;
    static constexpr int kRates[] = {6000,  8000,  9600,  11025, 12000, 16000, 22050, 24000,
                                     32000, 44100, 48000, 64000, 88200, 96000, 192000};
    constexpr quint32 kDsd = quint32(1) << 31;   // its samples are of eight bits each: not looked at
    const auto rateOf = [](const WavPackBlock &b) { return b.flags >> 23 & 15; };
    if (!first || rateOf(*first) == 15 || first->flags & kDsd)
        return std::nullopt;
    const std::optional<Tail> tail = fromTheEnd(bytes, pos, goOn, [&](const uchar *d, qint64 n) -> std::optional<Tail> {
        for (qint64 i = n - 32; i >= 0; --i) {
            const std::optional<WavPackBlock> b = d[i] == 'w' ? wavPackBlock(d + i) : std::nullopt;
            // A whole one that another follows, or a tag, or the end. (The
            // last may hold no sound, only the checksum of it all.)
            if (!b || b->samples == 0 || rateOf(*b) != rateOf(*first) || b->bytes > n - i)
                continue;
            const uchar *next = d + i + b->bytes;
            const qint64 left = n - i - b->bytes;
            if (left >= 4 && !is(next, "wvpk") && !is(next, "APET") && std::memcmp(next, "TAG", 3) != 0)
                continue;
            return Tail{b->start + b->samples, b->start + b->samples};
        }
        return std::nullopt;
    });
    if (!tail)
        return std::nullopt;
    const auto numberIn = [](const uchar *d, qint64 n) -> qint64 {
        for (qint64 i = 0; i + 32 <= n; ++i) {
            if (const std::optional<WavPackBlock> b = d[i] == 'w' ? wavPackBlock(d + i) : std::nullopt; b && b->samples > 0)
                return b->start;
        }
        return -1;
    };
    if ((first->total < 0 || tail->samples < first->total) && !oneStream(bytes, pos, tail->samples, goOn, numberIn))
        return std::nullopt;
    const double rate = kRates[rateOf(*first)];
    Count c;
    c.seconds = double(tail->samples - first->start) / rate;
    c.unstated = first->total < 0;
    if (tail->samples < first->total)
        c.claimedSeconds = double(first->total) / rate;
    return c.seconds > 0 ? std::optional<Count>(c) : std::nullopt;
}

// ---- Raw AAC -----------------------------------------------------------------

struct AdtsFrame {
    int bytes = 0;
    int samples = 0;
    int rate = 0;
};

// The AAC frame whose 7-byte ADTS header is at `h`, or bytes == 0 if it isn't one.
AdtsFrame adtsFrame(const uchar *h)
{
    static constexpr int kRates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                     22050, 16000, 12000, 11025, 8000,  7350};
    const int rate = h[2] >> 2 & 15;
    const int length = (h[3] & 3) << 11 | h[4] << 3 | h[5] >> 5;
    if (h[0] != 0xFF || (h[1] & 0xF6) != 0xF0 || rate >= int(std::size(kRates)) || length < 7)
        return {};
    return {length, 1024 * ((h[6] & 3) + 1), kRates[rate]};
}

std::optional<Count> countAac(FileBytes &bytes, const GoOn &goOn)
{
    // As countMpegAudio(): a frame counts if another follows it, or the
    // file ends there; a last one that isn't whole doesn't play. Looked at
    // in one step: a frame (8,191 bytes at most) and the next one's header.
    constexpr qint64 kLook = 8192 + 10;
    const qint64 size = bytes.size();
    qint64 pos = afterTags(bytes, goOn);
    qint64 askAt = pos;
    qint64 frames = 0, skipped = 0;
    double seconds = 0;
    while (pos + 7 <= size) {
        if (pos >= askAt) {
            if (goOn && !goOn())
                return std::nullopt;
            askAt = pos + FileBytes::kWindow;
        }
        const uchar *h = bytes.at(pos, std::min(size - pos, kLook));
        if (!h)
            return std::nullopt;
        const qint64 tag = size - pos >= 10 ? medialength::id3v2Bytes(h) : 0;
        const AdtsFrame f = adtsFrame(h);
        if (f.bytes > 0 && pos + f.bytes <= size) {
            const qint64 next = pos + f.bytes;
            const uchar *n = h + f.bytes;
            if (size - next < 7 || adtsFrame(n).bytes > 0 || std::memcmp(n, "ID3", 3) == 0
                || std::memcmp(n, "TAG", 3) == 0 || is(n, "APET")) {
                seconds += double(f.samples) / f.rate;
                ++frames;
                pos = next;
                medialength::pauseForTests();
                continue;
            }
        }
        // Tags stand between the songs of a recorded stream too.
        if (tag > 0 && tag <= size - pos) {
            pos += tag;
            continue;
        }
        ++pos;
        if (++skipped > FileBytes::kWindow && frames < 16)
            return std::nullopt;
    }
    if (frames < 16)
        return std::nullopt;
    Count c;
    c.seconds = seconds;
    c.unstated = true;
    return c;
}

} // namespace

bool counts(const QString &format)
{
    static const QStringList kCounted{QStringLiteral("flac"), QStringLiteral("ape"), QStringLiteral("wv"),
                                      QStringLiteral("tta"),  QStringLiteral("aiff"), QStringLiteral("au"),
                                      QStringLiteral("dsf"),  QStringLiteral("wav"), QStringLiteral("aac")};
    return kCounted.contains(format);
}

std::optional<Count> count(const QString &format, const QString &path, const std::function<bool()> &goOn)
{
    FileBytes bytes(path);
    if (!counts(format) || !bytes.open())
        return std::nullopt;
    const std::optional<Count> found = format == QLatin1String("flac")   ? countFlac(bytes, goOn)
                                       : format == QLatin1String("wv")   ? countWavPack(bytes, goOn)
                                       : format == QLatin1String("ape")  ? countApe(bytes, goOn)
                                       : format == QLatin1String("tta")  ? countTta(bytes, goOn)
                                       : format == QLatin1String("wav")  ? countWav(bytes, goOn)
                                       : format == QLatin1String("aiff") ? countAiff(bytes, goOn)
                                       : format == QLatin1String("au")   ? countAu(bytes)
                                       : format == QLatin1String("dsf")  ? countDsf(bytes)
                                                                         : countAac(bytes, goOn);
    // Cut shorter meanwhile: no count of anything.
    return bytes.cutNow() ? std::nullopt : found;
}

} // namespace soundlength
