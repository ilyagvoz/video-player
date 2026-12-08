#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>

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

/// How the app's log names mpv's `hwdec-current`: "software" for "no" or
/// nothing, else "hardware (<mpv's name>)", e.g. "hardware (d3d11va-copy)".
/// The app logs "[player] video decoder: <this>" once per file and decoder,
/// and the owner's local checks read that line (tests/formats/measure_decoding.py).
QString decoderDescription(const QString &hwdecCurrent);

/// mpv option names, newest first, for "fall back to software after the
/// first failed frame" (renamed in mpv 0.38; the old name is an alias there).
QStringList softwareFallbackOptionNames();

/// `codecs` (mpv's comma-separated hwdec-codecs list) without the codecs in
/// `remove`. Order is kept. "all" is returned as is: mpv has no "all but"
/// form, and the player never sets "all" itself.
QString codecListWithout(const QString &codecs, const QStringList &remove);

/// True for OpenGL renderers that draw on the CPU (Mesa llvmpipe/softpipe,
/// Apple Software Renderer, Microsoft's GDI Generic, SwiftShader...). mpv's
/// full renderer showed some formats black or misshapen on them; its simple
/// mode (gpu-dumb-mode) drew them all correctly.
bool isSoftwareGlRenderer(const QByteArray &glRenderer);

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
/// (the usual kind; one formatted case-sensitive keeps case).
/// A URL (https://..., not file://) is taken as written. A copy of a file
/// is a different file.
QString fileId(const QString &path);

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
