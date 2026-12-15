#pragma once

#include <QByteArray>
#include <QString>

/// Telling a video or song by what is inside it, for files whose names
/// don't say: no extension ("clip", saved from a chat app or a phone
/// backup), one the app doesn't know ("Show.S01E02", "AVSEQ01.DAT"), or a
/// wrong one (a video saved as "clip.txt", a download still named
/// "film.mp4.part"). No widgets, so it is unit-tested headless.
namespace media {

/// How much of a file looksLikeMedia() reads: one read, enough for an
/// MPEG transport stream's first three packets (3 x 192 bytes) and the
/// second frame of a 320 kbit/s MP3.
constexpr int kSniffBytes = 4096;

/// True if `head`, the start of a file, is that of a video or audio file
/// FFmpeg plays: MP4, MOV, M4A and 3GP (but not HEIC or AVIF pictures,
/// which are built the same way), Matroska and WebM, AVI, WAV, AIFF, MPEG
/// program and transport streams, MP3, AAC, FLAC, Ogg, Windows Media, FLV,
/// RealMedia, WavPack, Monkey's Audio, TTA, Musepack, CAF, Sun AU, AMR,
/// DSD, IVF and DV. Not pictures, text, documents, archives or programs,
/// whatever they hold after their first bytes, nor anything whose first
/// 64 bytes are all text (a note that starts "caffeine" or "MAC address"). Looks at no disk.
bool looksLikeMediaHead(const QByteArray &head);

/// True for the brand of an ISO file (its "ftyp" box) that is a picture's:
/// HEIC, HEIF, AVIF, a Canon raw, JPEG 2000. Such a file is built as an
/// MP4 is, so its brand alone tells it from one.
bool isPictureBrand(const QByteArray &brand);

/// How much of a file looksLikeOtherAppsFile() reads: one read, through a
/// ProTracker song's tag (bytes 1080 to 1083).
constexpr int kOtherAppsSniffBytes = 1084;

/// True if `head`, the start of a file, is plainly another program's: text
/// (a spreadsheet saved as DIF, a web page, a program's source, in UTF-8 or
/// UTF-16), a ZIP (a SketchUp material, an Office document), an Office
/// compound file (a Microsoft Project plan) or Java's serialized objects (a
/// .ser a Java program saved). No video or song starts so, of
/// the formats whose type names those programs use too. Text in UTF-8 is
/// text through all of `head`, without a tracker song's tag: a tracker
/// song (.mod) can start with 64 bytes of text, its title and a first
/// instrument's name. False for an empty head: nothing to tell by. Looks
/// at no disk.
bool looksLikeOtherAppsHead(const QByteArray &head);

/// looksLikeOtherAppsHead() of the first kOtherAppsSniffBytes of the file at
/// `path`: one read. False if it can't be read, or is only in the cloud
/// (cloudfiles::isCloudOnly()): such a file is judged by its name. Not on
/// the window's thread (a network drive's round trip).
bool looksLikeOtherAppsFile(const QString &path);

/// What one look inside a file (lookForOtherApps()) found.
enum class OtherAppsLook {
    Unread,         ///< not read: only in the cloud, can't be opened, or empty
    OtherApps,      ///< read, and plainly another program's (looksLikeOtherAppsHead())
    NotOtherApps,   ///< read, and not another program's: media, as far as its name and first bytes tell
};

/// looksLikeOtherAppsFile(), telling a file that was read and found not to
/// be another program's from one that wasn't read at all: only the first
/// is any proof that the files named like it are media. One read, as there.
OtherAppsLook lookForOtherApps(const QString &path);

/// looksLikeMediaHead() of the first kSniffBytes of the file at `path`:
/// one read. False if it can't be read, or is only in the cloud (iCloud
/// Drive, OneDrive: cloudfiles::isCloudOnly()), where a read would download
/// the whole file first. On a network drive that read is a round trip to
/// the server, so never call it on the window's thread.
bool looksLikeMedia(const QString &path);

} // namespace media
