#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include "WindowsPaths.h"

class QSettings;

/// How the player picks a decoder and a drawing mode, so a hardware decoder
/// or a graphics driver that does not work costs as little time as possible.
/// Pure functions and small state machines; MpvPlayer and MpvVideoWidget
/// apply them. No libmpv calls here, so the unit tests need no media.
///
/// Background (seen on GitHub's macOS machines, a virtual Mac): Apple's
/// VideoToolbox decoder failed on every ProRes frame and rebuilt its session
/// each time (about 2.3 s per try). With mpv's defaults (hwdec=auto-safe,
/// three failed frames before giving up, then the same decoder again in its
/// "copy" mode) a 1-second clip took 30 s to start; software took 2.4 s.
namespace playback {

/// The `hwdec` option for the on-screen player.
/// macOS: "videotoolbox" alone. Its "-copy" mode runs the same decoder, so
/// when one fails the other does too, and trying it only doubles the wait.
/// Elsewhere: "auto-safe" (mpv's list of decoders known to work).
QString hwdecOption();

/// The `hwdec` value that decodes as `hwdec` does but hands the frames over
/// in memory (mpv's "-copy" modes), for a file whose frames a video filter
/// cuts (ContainerCrop.h): "auto-safe" -> "auto-copy-safe", "auto" ->
/// "auto-copy", "videotoolbox" -> "videotoolbox-copy", "d3d11va" ->
/// "d3d11va-copy"; each entry of a list ("vaapi,vdpau") so. Software
/// ("no", empty) and a copy mode already are returned as they are.
QString copyBackHwdec(const QString &hwdec);

/// Whether mpv is to open `path`: any file on a disk, and of links (whatever
/// has "://" in it) those to a file or a web stream: file, http, https, rtsp,
/// rtsps, rtmp, rtmps, rtmpt, rtmpe, rtp, srtp, mms, mmsh, mmst and srt, in
/// capitals too.
/// mpv knows other kinds, which are not for playing what a person opens, and
/// the player has some of its own ("vpwav://", LocalStreams.h), which it alone
/// makes: a link of those is not opened, wherever it came from (a playlist, a
/// command line, a drop), and fails as one that can't be played
/// (MpvPlayer::describeLoadError()). This is the one list of them, and
/// MpvPlayer asks here for all it has mpv load. (The looks at a film's
/// pictures with an mpv of their own, BarProbe and VrFinder, take no links.)
bool mayOpen(const QString &path);

/// How the app's log names mpv's `hwdec-current`: "software" for "no" or
/// nothing, else "hardware (<mpv's name>)", e.g. "hardware (d3d11va-copy)".
/// The app logs "[player] video decoder: <this>" once per file and decoder,
/// and the owner's local checks read that line (tests/formats/measure_decoding.py).
QString decoderDescription(const QString &hwdecCurrent);

/// mpv option names, newest first, for "fall back to software after the
/// first failed frame" (renamed in mpv 0.38; the old name is an alias there).
QStringList softwareFallbackOptionNames();

/// mpv options that keep its built-in Lua scripts from loading, each set to
/// "no": the stats overlay, the console and its commands, the auto-profile
/// watcher, the track menu, panning and the context menu. The app has its
/// own controls and passes no key to mpv (input-default-bindings=no), so
/// none of them could be reached, yet each started a Lua interpreter of its
/// own in every player and took part of mpv's messages (the console keeps
/// mpv's log). Names differ across mpv versions (0.37 on Linux, 0.41+ in
/// the Windows and Mac builds): a version sets those it knows.
QStringList builtinScriptOffOptions();

/// `codecs` (mpv's comma-separated hwdec-codecs list) without the codecs in
/// `remove`. Order is kept. "all" is returned as is: mpv has no "all but"
/// form, and the player never sets "all" itself.
QString codecListWithout(const QString &codecs, const QStringList &remove);

/// True for OpenGL renderers that draw on the CPU (Mesa llvmpipe/softpipe,
/// Apple Software Renderer, Microsoft's GDI Generic, SwiftShader...). mpv's
/// full renderer showed some formats black or misshapen on them; its simple
/// mode (gpu-dumb-mode) drew them all correctly.
bool isSoftwareGlRenderer(const QByteArray &glRenderer);

/// The `vf` value that shows an HDR10 video whose file lost its colour tags
/// as HDR10, or empty to leave the video as mpv shows it.
///
/// `decoderParams` is mpv's `video-dec-params` (what the decoder says, before
/// mpv guesses anything). HDR10 is PQ brightness with BT.2020 colours, and its
/// files carry mastering-display or content-light data (max-luma, max-cll).
/// When a file has that data but no transfer tag (gamma "auto"), it was
/// HDR10 whose tags a converter or muxer dropped: mpv would guess an SDR
/// picture (BT.1886) and show it grey and washed out. The returned mpv
/// `format` filter puts PQ back, and BT.2020 for the primaries and matrix
/// that are untagged too; tags the file has are kept. It also repeats the
/// file's HDR data (min-luma, max-luma, max_cll, max_fall), which mpv drops
/// when a filter changes the transfer: without it, tone mapping assumes the
/// brightest possible master and shows the picture too dark. Values past
/// 10000 nits, which mpv's filter refuses, are capped. A file with any
/// transfer tag, or with no HDR data, is left alone, so a 10-bit SDR file
/// without tags (common) is never darkened. `dolbyVision`: a Dolby Vision
/// stream, whose own metadata decides its colours; left alone.
QString untaggedHdr10Filter(const QVariantMap &decoderParams, bool dolbyVision);

/// Whether the mpv of `mpvVersion` (its mpv-version property, like
/// "mpv 0.37.0" or "mpv v0.40.0-dirty") takes untaggedHdr10Filter()'s
/// filter. mpv's `format` filter has the HDR data options (min-luma,
/// max-luma, max_cll, max_fall) from 0.41 on; before that it refuses the
/// filter, which then changes nothing on screen. mpv 0.38 to 0.40 log an
/// error for each such file; 0.37 and older also free the refused filter's
/// settings twice when the next file starts: the player crashed on Next
/// from one such file to another. An unknown version is taken as new (the
/// Windows and macOS builds have newer mpv).
bool formatFilterTakesHdrData(const QString &mpvVersion);

/// `filter` ("name=key=value:key=value", as untaggedHdr10Filter() gives it)
/// as one entry of mpv's video filter list in node form ({name, params}),
/// to add to the filters a file already has; empty for an empty `filter`.
/// Values must hold no ':' or '=' (names and numbers).
QVariantMap mpvFilterEntry(const QString &filter);

/// The `format` filter options (":dw=W:dh=H") for a frame of `frameSize`
/// ("WxH", any "+X+Y" after it ignored) in the pixel shape of `params`
/// (mpv's image parameters: w, h, dw, dh, crop-w, crop-h; the shape is the
/// display size over the part its crop mark shows), or empty when either
/// gives no size. Used by untaggedHdr10Shape().
QString keepCroppedShapeOptions(const QVariantMap &params, const QString &frameSize);

/// The `format` filter options (":dw=W:dh=H") that keep the picture's shape
/// when the colour filter for untagged HDR10 is added after `filters` (the
/// file's own, node form), or empty when mpv's own reckoning is right.
/// mpv's format filter works the shape out again from the frame it gets
/// and the crop mark on it, which goes wrong in two cases: after a
/// container's crop filter (the frame is cut, the mark still rides on it:
/// 448x140 for 320x140), and with a crop left as mpv's mark alone (411x140).
/// The shape is the pixels' as mpv shows them: `videoParams` is mpv's
/// `video-params` (the container's pixel shape and crop mark included;
/// `video-dec-params` has neither), `videoCrop` its `video-crop`, used only
/// when the crop filter's own size can't be read.
QString untaggedHdr10Shape(const QVariantMap &videoParams, const QVariantList &filters, const QString &videoCrop);

/// Watches one file's start: did the hardware decoder fail before showing a
/// single frame, so mpv switched to software? Feed it mpv's events in order.
class HwdecFailureDetector
{
public:
    /// How the hardware decoder did on one file's first frame.
    enum class Outcome {
        None,             // nothing to say: no hardware decoder for this file,
                          // or already decided for this file
        HardwareWorked,   // a hardware decoder showed the first frame
        HardwareFailed,   // it failed before the first frame; software took over
    };

    /// A new file starts (MPV_EVENT_START_FILE).
    void fileStarted();
    /// One mpv log line (prefix as mpv gives it, e.g. "vd"). Needs log
    /// level "warn" or more verbose.
    void logLine(const QString &prefix, const QString &text);
    /// mpv's `hwdec-current` became known for this file ("no" = software).
    /// Decides once per file; later calls return None. A later failure in
    /// the middle of a file (one damaged frame) never counts.
    Outcome hwdecReported(const QString &hwdecCurrent);

private:
    bool m_sawHardwareError = false;
    bool m_decided = true;   // nothing to decide before the first file
};

/// Codecs whose hardware decoder failed on this computer, kept in QSettings
/// so the next file of that codec goes straight to software. An entry lasts
/// kRememberDays days and only for the app version that wrote it, so a fixed
/// driver, macOS update or newer libmpv gets tried again.
///
/// A failure on one file alone is not enough: a damaged file fails its first
/// frame in hardware just as a broken decoder does, and mpv can't tell them
/// apart. So a codec is remembered only when the hardware decoder failed on
/// the first frame of two different files, with no file of that codec shown
/// by the hardware decoder in between. The first failure is kept as a
/// "suspect" (same lifetime rules); a hardware success forgets it. Each file
/// that fails still plays: mpv decodes it again in software at once.
namespace hwdecmemory {

inline constexpr char kSettingsGroup[] = "hwdecSoftwareOnly";
inline constexpr char kSuspectGroup[] = "hwdecSuspect";
/// Written by the app before the two-file rule, when one failure was enough
/// (possibly one damaged file). Deleted on load, so those codecs get
/// hardware decoding again at once.
inline constexpr char kLegacyGroup[] = "hwdecFailed";
inline constexpr int kRememberDays = 14;

/// The codecs still remembered at `now` for `appVersion`, sorted. Also
/// deletes stale entries and stale suspects, and the old one-failure list.
QStringList load(QSettings &settings, const QString &appVersion, const QDateTime &now);
/// Remembers `codec` (an mpv codec name such as "prores") from `now` on.
void remember(QSettings &settings, const QString &codec, const QString &appVersion,
              const QDateTime &now);

/// True if some codec has a lone failure on record (call after load()).
/// While none has, a hardware success needs no look at the settings.
bool anySuspect(QSettings &settings);

/// A short, stable id for one file, so the settings tell files apart
/// without holding their names. The same file reached by another spelling
/// of its path gets the same id, so one damaged file can't count twice: a
/// local file is named by its canonical path (symbolic links resolved, "."
/// and ".." removed), on Windows the path that the system gives for the
/// open file (long names, not 8.3 short ones, and a network drive's share
/// path), and case-folded on Windows and on a macOS disk that ignores case
/// (the usual kind; one formatted case-sensitive keeps case). On macOS a
/// path through the system's own way to the data disk
/// (/System/Volumes/Data/Users/...) counts as the usual one (/Users/...).
/// A URL (https://..., not file://) is taken as written. A copy of a file
/// is a different file.
QString fileId(const QString &path);

/// The macOS part of localFileKey() below, here so that the tests can run
/// its logic on any computer with any answer from the disk, and check on a
/// Mac that localFileKey() really goes through it (tests/tst_playback.cpp).
/// Only macOS builds call these from the app.
namespace mac {

/// What the disk of `path` says about case: `pathconf(path,
/// _PC_CASE_SENSITIVE)`, 1 if it keeps case, 0 if it ignores case (the
/// usual Mac disk), -1 if it can't tell (the file is gone, or a disk that
/// doesn't say). Always -1 off macOS.
long caseSensitivity(const QString &path);

/// `canonicalPath` as the Mac's usual disks see it, given `caseSensitive`
/// (caseSensitivity()'s answer for it): one Unicode form (NFC: an accented
/// letter as one character, not two) and case-folded, unless the disk keeps
/// case (1), where the path is returned exactly as given.
QString pathKey(const QString &canonicalPath, long caseSensitive);

/// `canonicalPath` without the Mac's own way to its data disk: since macOS
/// 10.15 a file such as /Users/me/a.mp4 can also be opened as
/// /System/Volumes/Data/Users/me/a.mp4, and the real-path lookup can keep that
/// longer spelling. A path under `dataRoot` becomes `root` + the rest only
/// when that shorter path is the very same file (same disk, same file
/// number); else it is returned unchanged. The defaults are the Mac's;
/// tests pass folders of their own.
QString withoutDataVolume(const QString &canonicalPath,
                          const QString &dataRoot = QStringLiteral("/System/Volumes/Data"),
                          const QString &root = QString());

/// The question localFileKey() asks the disk: caseSensitivity() in the app.
using CaseQuery = long (*)(const QString &path);

/// localFileKey()'s macOS step for a canonical path (or a gone file's cleaned one):
/// withoutDataVolume(), then pathKey() with `askCase`'s answer for that path.
QString key(const QString &canonicalPath, CaseQuery askCase);

} // namespace mac

/// What fileId() names a local file by, before it is hashed: the canonical
/// path, spelled as described at fileId(). On macOS `askCase` is the
/// question put to the disk, and on Windows `askWindows` the one put to the
/// system for the open file's path (windowspaths::finalPath()); each is
/// unused elsewhere. The app always uses the defaults; the tests pass
/// stand-ins to see that they are asked, and followed.
QString localFileKey(const QString &path, mac::CaseQuery askCase = &mac::caseSensitivity,
                     windowspaths::FinalPathQuery askWindows = &windowspaths::systemFinalPath);

/// What one file's outcome meant for its codec.
enum class Result {
    Nothing,        // no change
    FirstFailure,   // this file failed; the codec is a suspect, not remembered
    Remembered,     // a second, different file failed: software from now on
    Cleared,        // the hardware decoder worked: an earlier suspect is forgotten
};

/// Records one file's outcome (HwdecFailureDetector) for `codec`, where
/// `file` is fileId() of that file.
Result record(QSettings &settings, HwdecFailureDetector::Outcome outcome, const QString &codec,
              const QString &file, const QString &appVersion, const QDateTime &now);

} // namespace hwdecmemory

} // namespace playback
