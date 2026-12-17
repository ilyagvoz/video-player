#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QtGlobal>

class QIODevice;
struct mpv_handle;

/// Amiga IFF sound (.8svx, .svx, .iff, and .16sv for 16 bits: samplers',
/// trackers' and games' sounds), read as an AIFF file.
///
/// FFmpeg's IFF reader (libavformat/iff.c) hands over the whole of such a
/// sound's BODY as one packet, stamped 0:00: mpv found the end of the file
/// at once ("lavf EOF reached" within 2 ms of the start), and its clock
/// stood at 0:00 while the sound played on to its end. A skip landed, the
/// clock moved 0.75 s, and stood still again; and in a packed one (Fibonacci
/// deltas, 4 bits a sample), FFmpeg's seek counted the packed bytes as
/// samples, so a skip past the middle ended the sound (mpv 0.41 with FFmpeg
/// 8.0.1, and the Windows build's libmpv under Wine, 17 December 2026).
///
/// So the app hands mpv such a file through a stream of its own ("vpiff://",
/// mpv's stream_cb API) that reads it as an AIFF: a COMM chunk (channels,
/// sample frames, bits, rate) and an SSND chunk of the same samples, signed
/// and big-endian, as IFF's are, the channels interleaved (IFF keeps each
/// channel whole, left then right), and packed ones unpacked. FFmpeg's AIFF
/// reader hands over 4 KB at a time with its time, and finds any sample by
/// its place: the clock runs with the sound, and a skip lands where it was
/// asked to. The file's name, author, copyright and notes (NAME, AUTH,
/// "(c) ", ANNO) go along as AIFF's own chunks of the same names. The file
/// on disk is never changed.
///
/// The samples are those FFmpeg plays from the file: all of its BODY, every
/// octave of an instrument and its loop, at the rate its VHDR states, and
/// as many channels as its CHAN chunk says (6: stereo; else one). Fibonacci-
/// packed sound is unpacked as EA's 8SVX specification does it (D1Unpack:
/// each byte's high nibble first, a sum that wraps in a byte), the way real
/// files are packed; FFmpeg's decoder takes each byte's low nibble first,
/// and played them with a small error. Exponential packing, which only
/// FFmpeg knows, is unpacked as FFmpeg does it, so it sounds as before.
namespace amigasound {

/// How an IFF 8SVX or 16SV file holds its sound, as FFmpeg's iff.c reads it.
struct Layout {
    enum class Packing { None, Fibonacci, Exponential };
    bool valid = false;
    int bits = 8;            ///< 8 (8SVX) or 16 (16SV)
    int channels = 1;        ///< 1, or 2 with a CHAN chunk of 6 or more
    quint32 rate = 0;        ///< samples a second, from VHDR
    Packing packing = Packing::None;
    qint64 bodyPos = 0;      ///< where the BODY's bytes start in the file
    qint64 bodySize = 0;     ///< the BODY's bytes that are in the file
    /// The file's text chunks (NAME, AUTH, "(c) ", ANNO), each whole: its
    /// name, its size and its bytes, padded to an even length.
    QList<QByteArray> texts;

    /// Sample frames (a sample of each channel).
    qint64 frames() const;
    /// The bytes of a sample frame in the AIFF (channels × bits / 8).
    int frameBytes() const { return channels * bits / 8; }
};

/// Reads the IFF chunks of `file` (open, any position): a valid layout for
/// an 8SVX or 16SV FORM with a VHDR of a rate above 0, a known packing (8SVX
/// only: 16SV is always plain), and a BODY with at least one sample frame
/// in it; else not valid (other IFF files, MAUD, a 64-bit FRM8, damage).
/// Reads only the chunks' headers, and the small ones it needs. Leaves the
/// position where it was.
Layout read(QIODevice &file);

/// True for the names the app offers Amiga sound by (.8svx, .svx, .iff,
/// .16sv).
bool isAmigaSoundFileName(const QString &path);

/// read() on the file at `path`: whether it is such a sound.
bool isAmigaSound(const QString &path);

/// The AIFF's bytes before the first sample, for `layout`: FORM, COMM, the
/// text chunks, and the SSND chunk's header.
QByteArray aiffHeader(const Layout &layout);

/// The AIFF's size in bytes, for `layout`.
qint64 aiffSize(const Layout &layout);

/// For tests: `bytes` bytes of the AIFF that the stream reads for the file
/// at `path`, from its byte `from`, read as mpv reads them after a seek
/// there (a stream opened anew); all of the rest with -1. Empty if it isn't
/// such a sound.
QByteArray aiffOf(const QString &path, qint64 from = 0, qint64 bytes = -1);

/// Registers the "vpiff" protocol on this mpv core (call once). False if
/// libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv for the sound at `path`.
QString streamUrl(const QString &path);

} // namespace amigasound
