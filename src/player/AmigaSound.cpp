#include "AmigaSound.h"

#include "player/LocalStreams.h"

#include <mpv/client.h>
#include <mpv/stream_cb.h>

#include <QFile>
#include <QFileInfo>
#include <QUrl>

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace amigasound {

namespace {

constexpr char kProtocol[] = "vpiff";
// Chunks looked at before giving up (an 8SVX file has a handful: VHDR,
// NAME, ANNO, CHAN, BODY...).
constexpr int kMaxChunks = 256;
// A text chunk longer than this is left out of the AIFF.
constexpr qint64 kMostTextBytes = 64 * 1024;
// The AIFF's sizes are 32-bit, and FFmpeg's IFF reader takes a BODY of at
// most INT_MAX bytes: a sound that would make a larger AIFF is left to it.
constexpr qint64 kMostAiffBytes = 0x7fffffffLL;
// Packed sound: the sum is kept before every this many packed bytes of a
// channel, so that a read anywhere unpacks at most this much before it.
constexpr qint64 kStepBytes = 4096;

// The steps of a packed sample (a nibble's value), by packing.
constexpr qint8 kFibonacci[16] = {-34, -21, -13, -8, -5, -3, -2, -1, 0, 1, 2, 3, 5, 8, 13, 21};
constexpr qint8 kExponential[16] = {-128, -64, -32, -16, -8, -4, -2, -1, 0, 1, 2, 4, 8, 16, 32, 64};

bool is(const char *p, const char *name)
{
    return std::memcmp(p, name, 4) == 0;
}

quint32 be32(const char *p)
{
    return quint32(quint8(p[0])) << 24 | quint32(quint8(p[1])) << 16 | quint32(quint8(p[2])) << 8
           | quint32(quint8(p[3]));
}

quint16 be16(const char *p)
{
    return quint16(quint8(p[0]) << 8 | quint8(p[1]));
}

void putBe32(QByteArray &out, quint32 v)
{
    const char b[4] = {char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
    out.append(b, 4);
}

void putBe16(QByteArray &out, quint16 v)
{
    const char b[2] = {char(v >> 8), char(v)};
    out.append(b, 2);
}

// An 80-bit IEEE extended number, as AIFF states its rate.
void putExtended(QByteArray &out, quint32 value)
{
    char e[10] = {};
    if (value) {
        int exponent = 31;
        while (!(value & (1u << exponent)))
            --exponent;
        const quint64 mantissa = quint64(value) << (63 - exponent);
        const quint16 signAndExponent = quint16(16383 + exponent);
        e[0] = char(signAndExponent >> 8);
        e[1] = char(signAndExponent);
        for (int i = 0; i < 8; ++i)
            e[2 + i] = char(mantissa >> (56 - 8 * i));
    }
    out.append(e, 10);
}

qint64 dataBytes(const Layout &layout)
{
    return layout.frames() * layout.frameBytes();
}

// The AIFF of a file, read piece by piece wherever mpv asks.
struct Stream {
    QFile file;
    Layout layout;
    bool asItIs = false;   // not such a sound (any more): the file's own bytes
    QByteArray header;
    qint64 data = 0;       // the samples' bytes
    qint64 total = 0;      // the AIFF's
    qint64 pos = 0;
    // Packed sound: each channel's sum before every kStepBytes of its packed
    // bytes, found as far as reading has gone.
    std::vector<qint8> sums[2];
    QByteArray in;

    bool readAt(qint64 at, char *to, qint64 n)
    {
        return file.seek(at) && file.read(to, n) == n;
    }

    // Channel `c`'s packed bytes: where they start, and how many.
    qint64 packedStart(int c) const { return layout.bodyPos + c * (layout.bodySize / layout.channels) + 2; }
    qint64 packedBytes() const { return layout.bodySize / layout.channels - 2; }

    // The sum after the step of nibble `nibble` from `x`.
    qint8 step(qint8 x, int nibble) const
    {
        if (layout.packing == Layout::Packing::Fibonacci)
            return qint8(quint8(x + kFibonacci[nibble]));   // wraps, as the specification's byte does
        return qint8(std::clamp(x + kExponential[nibble], -128, 127));   // FFmpeg's 8svx.c clips
    }

    // A packed byte's nibbles in the order they play: the high one first
    // (EA's specification, D1Unpack), but the low one first in exponential
    // packing, as FFmpeg's 8svx.c takes them.
    void nibbles(quint8 b, int &first, int &second) const
    {
        if (layout.packing == Layout::Packing::Fibonacci) {
            first = b >> 4;
            second = b & 0xf;
        } else {
            first = b & 0xf;
            second = b >> 4;
        }
    }

    // Channel `c`'s sum before packed byte `k * kStepBytes`.
    bool sumBefore(int c, qint64 k, qint8 &sum)
    {
        std::vector<qint8> &known = sums[c];
        if (known.empty()) {
            char first[2];
            if (!readAt(packedStart(c) - 2, first, 2))
                return false;
            known.push_back(qint8(first[1]));   // the first value, after a pad byte
        }
        while (qint64(known.size()) <= k) {
            const qint64 from = (qint64(known.size()) - 1) * kStepBytes;
            in.resize(kStepBytes);
            if (!readAt(packedStart(c) + from, in.data(), kStepBytes))
                return false;
            qint8 x = known.back();
            for (const char byte : std::as_const(in)) {
                int a, b;
                nibbles(quint8(byte), a, b);
                x = step(step(x, a), b);
            }
            known.push_back(x);
        }
        sum = known[size_t(k)];
        return true;
    }

    // Channel `c`'s samples `first` to `first + count`, signed 8-bit, into
    // every `stride`th byte of `to`.
    bool unpack(int c, qint64 first, qint64 count, char *to, int stride)
    {
        const qint64 fromByte = first / 2;
        const qint64 k = fromByte / kStepBytes;
        qint8 x = 0;
        if (!sumBefore(c, k, x))
            return false;
        const qint64 start = k * kStepBytes;
        const qint64 end = (first + count + 1) / 2;   // past the last byte needed
        in.resize(end - start);
        if (!readAt(packedStart(c) + start, in.data(), end - start))
            return false;
        qint64 sample = start * 2;
        for (const char byte : std::as_const(in)) {
            int nib[2];
            nibbles(quint8(byte), nib[0], nib[1]);
            for (const int n : nib) {
                x = step(x, n);
                if (sample >= first && sample < first + count)
                    to[(sample - first) * stride] = char(x);
                ++sample;
            }
        }
        return true;
    }

    // `n` bytes of the samples, from their byte `from`.
    bool samples(qint64 from, char *to, qint64 n)
    {
        if (layout.channels == 1 && layout.packing == Layout::Packing::None)
            return readAt(layout.bodyPos + from, to, n);
        // Whole frames around them, made and then cut.
        const int frame = layout.frameBytes();
        const qint64 first = from / frame;
        const qint64 count = (from + n + frame - 1) / frame - first;
        QByteArray made(count * frame, Qt::Uninitialized);
        if (layout.packing == Layout::Packing::None) {
            const int bytes = layout.bits / 8;
            const qint64 plane = layout.frames() * bytes;
            QByteArray one(count * bytes, Qt::Uninitialized);
            for (int c = 0; c < layout.channels; ++c) {
                if (!readAt(layout.bodyPos + c * plane + first * bytes, one.data(), one.size()))
                    return false;
                for (qint64 i = 0; i < count; ++i)
                    std::memcpy(made.data() + i * frame + c * bytes, one.constData() + i * bytes, size_t(bytes));
            }
        } else {
            for (int c = 0; c < layout.channels; ++c) {
                if (!unpack(c, first, count, made.data() + c, frame))
                    return false;
            }
        }
        std::memcpy(to, made.constData() + (from - first * frame), size_t(n));
        return true;
    }

    // `n` bytes of the AIFF from `at`.
    bool fill(qint64 at, char *to, qint64 n)
    {
        while (n > 0) {
            qint64 part = 0;
            if (at < header.size()) {
                part = std::min<qint64>(n, header.size() - at);
                std::memcpy(to, header.constData() + at, size_t(part));
            } else if (at < header.size() + data) {
                part = std::min<qint64>(n, header.size() + data - at);
                if (!samples(at - header.size(), to, part))
                    return false;
            } else {
                part = n;   // the pad byte after an odd SSND
                std::memset(to, 0, size_t(part));
            }
            at += part;
            to += part;
            n -= part;
        }
        return true;
    }
};

bool prepare(Stream &s)
{
    s.layout = read(s.file);
    s.asItIs = !s.layout.valid;
    if (s.asItIs)
        return true;
    s.header = aiffHeader(s.layout);
    s.data = dataBytes(s.layout);
    s.total = aiffSize(s.layout);
    return true;
}

int64_t streamRead(void *cookie, char *buf, uint64_t nbytes)
{
    auto *s = static_cast<Stream *>(cookie);
    if (s->asItIs) {
        const qint64 n = s->file.read(buf, qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 30)));
        return n < 0 ? -1 : n;
    }
    const qint64 n = std::min<qint64>(qint64(std::min<uint64_t>(nbytes, uint64_t(1) << 20)), s->total - s->pos);
    if (n <= 0)
        return 0;
    if (!s->fill(s->pos, buf, n))
        return -1;
    s->pos += n;
    return n;
}

int64_t streamSeek(void *cookie, int64_t offset)
{
    auto *s = static_cast<Stream *>(cookie);
    if (s->asItIs)
        return offset >= 0 && s->file.seek(offset) ? offset : int64_t(MPV_ERROR_GENERIC);
    if (offset < 0 || offset > s->total)
        return MPV_ERROR_GENERIC;
    s->pos = offset;
    return offset;
}

int64_t streamSize(void *cookie)
{
    auto *s = static_cast<Stream *>(cookie);
    return s->asItIs ? s->file.size() : s->total;
}

void streamClose(void *cookie)
{
    delete static_cast<Stream *>(cookie);
}

int streamOpen(void *, char *uri, mpv_stream_cb_info *info)
{
    const QByteArray prefix = QByteArray(kProtocol) + "://";
    const QByteArray url(uri);
    if (!url.startsWith(prefix))
        return MPV_ERROR_LOADING_FAILED;
    auto *s = new Stream;
    // Looked at again here: the file may have changed since it was looked
    // at as mpv opened it (localstreams::OnLoad). Not such a sound now, it
    // is read as it is.
    if (!localstreams::openToRead(s->file, QUrl::fromPercentEncoding(url.mid(prefix.size()))) || !prepare(*s)) {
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

qint64 Layout::frames() const
{
    if (!channels || !bits)
        return 0;
    if (packing == Packing::None)
        return bodySize / (qint64(channels) * (bits / 8));
    // Each channel: a pad byte and the first value, then two samples a byte.
    return std::max<qint64>(0, bodySize / channels - 2) * 2;
}

Layout read(QIODevice &file)
{
    Layout layout;
    if (file.isSequential())
        return layout;   // a pipe: nothing to seek in, nor would the stream be
    const qint64 start = file.pos();
    const qint64 size = file.size();
    char head[12];
    if (!file.seek(0) || file.read(head, 12) != 12 || !is(head, "FORM")
        || !(is(head + 8, "8SVX") || is(head + 8, "16SV"))) {
        file.seek(start);
        return layout;
    }
    // As FFmpeg's iff.c reads them: chunk after chunk to the end of the
    // file, whatever the FORM's size says; a VHDR sets the rate, the
    // packing and one channel, a CHAN after it two (6 or more), and the
    // last BODY is the sound.
    const bool sixteen = is(head + 8, "16SV");
    bool header = false;
    bool body = false;
    int compression = -1;
    qint64 at = 12;
    for (int i = 0; i < kMaxChunks && at + 8 <= size; ++i) {
        char chunk[8];
        if (!file.seek(at) || file.read(chunk, 8) != 8)
            break;
        const qint64 length = be32(chunk + 4);
        if (is(chunk, "VHDR")) {
            char vhdr[16] = {};
            if (length < 14 || file.read(vhdr, std::min<qint64>(length, 16)) != std::min<qint64>(length, 16)) {
                file.seek(start);
                return layout;   // FFmpeg reads no sound from it either
            }
            layout.rate = be16(vhdr + 12);
            compression = length >= 16 ? quint8(vhdr[15]) : -1;
            layout.channels = 1;
            header = true;
        } else if (is(chunk, "CHAN")) {
            char chan[4];
            if (!header || length < 4 || file.read(chan, 4) != 4) {
                file.seek(start);
                return layout;
            }
            layout.channels = be32(chan) < 6 ? 1 : 2;
        } else if (is(chunk, "BODY")) {
            layout.bodyPos = at + 8;
            layout.bodySize = std::max<qint64>(0, std::min(length, size - layout.bodyPos));
            body = true;
        } else if (is(chunk, "NAME") || is(chunk, "AUTH") || is(chunk, "(c) ") || is(chunk, "ANNO")) {
            if (length <= kMostTextBytes) {
                QByteArray text(chunk, 8);
                const QByteArray bytes = file.read(length);
                if (bytes.size() == length) {
                    text += bytes;
                    if (length & 1)
                        text += '\0';
                    layout.texts.append(text);
                }
            }
        }
        at += 8 + length + (length & 1);
    }
    file.seek(start);
    if (!header || !body || layout.rate == 0)
        return layout;
    layout.bits = sixteen ? 16 : 8;
    if (!sixteen) {
        // FFmpeg plays 8SVX with no packing stated (a VHDR of 14 or 15
        // bytes) or another one not at all.
        if (compression == 0)
            layout.packing = Layout::Packing::None;
        else if (compression == 1)
            layout.packing = Layout::Packing::Fibonacci;
        else if (compression == 2)
            layout.packing = Layout::Packing::Exponential;
        else
            return layout;
        // And packed sound only with a sample after each channel's first
        // two bytes (8svx.c).
        if (layout.packing != Layout::Packing::None && layout.bodySize < 3 * layout.channels)
            return layout;
    }
    if (layout.frames() < 1 || aiffSize(layout) > kMostAiffBytes)
        return layout;
    layout.valid = true;
    return layout;
}

bool isAmigaSoundFileName(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("8svx") || suffix == QLatin1String("svx") || suffix == QLatin1String("iff")
           || suffix == QLatin1String("16sv");
}

bool isAmigaSound(const QString &path)
{
    QFile file;
    return localstreams::openToRead(file, path) && read(file).valid;
}

QByteArray aiffHeader(const Layout &layout)
{
    const qint64 data = dataBytes(layout);
    qint64 texts = 0;
    for (const QByteArray &text : layout.texts)
        texts += text.size();
    QByteArray out;
    out += "FORM";
    putBe32(out, quint32(4 + 8 + 18 + texts + 8 + 8 + data + (data & 1)));
    out += "AIFF";
    out += "COMM";
    putBe32(out, 18);
    putBe16(out, quint16(layout.channels));
    putBe32(out, quint32(layout.frames()));
    putBe16(out, quint16(layout.bits));
    putExtended(out, layout.rate);
    for (const QByteArray &text : layout.texts)
        out += text;
    out += "SSND";
    putBe32(out, quint32(8 + data));
    putBe32(out, 0);   // offset
    putBe32(out, 0);   // block size
    return out;
}

qint64 aiffSize(const Layout &layout)
{
    qint64 texts = 0;
    for (const QByteArray &text : layout.texts)
        texts += text.size();
    const qint64 data = dataBytes(layout);
    return 12 + 8 + 18 + texts + 8 + 8 + data + (data & 1);
}

QByteArray aiffOf(const QString &path, qint64 from, qint64 bytes)
{
    Stream s;
    if (!localstreams::openToRead(s.file, path) || !prepare(s) || s.asItIs || from < 0 || from > s.total)
        return {};
    QByteArray out(bytes < 0 ? s.total - from : std::min(bytes, s.total - from), Qt::Uninitialized);
    if (!s.fill(from, out.data(), out.size()))
        return {};
    return out;
}

bool registerProtocol(mpv_handle *mpv)
{
    return mpv_stream_cb_add_ro(mpv, kProtocol, nullptr, streamOpen) >= 0;
}

QString streamUrl(const QString &path)
{
    return QLatin1String(kProtocol) + QLatin1String("://")
           + QString::fromLatin1(QUrl::toPercentEncoding(path));
}

} // namespace amigasound
