#include "PlaybackPolicy.h"

#include <QCryptographicHash>
#include <QSettings>

namespace playback {

QString hwdecOption()
{
#ifdef Q_OS_MACOS
    return QStringLiteral("videotoolbox");
#else
    return QStringLiteral("auto-safe");
#endif
}

QString decoderDescription(const QString &hwdecCurrent)
{
    const QString hw = hwdecCurrent.trimmed();
    if (hw.isEmpty() || hw == QLatin1String("no"))
        return QStringLiteral("software");
    return QStringLiteral("hardware (%1)").arg(hw);
}

QStringList softwareFallbackOptionNames()
{
    return {QStringLiteral("hwdec-software-fallback"),
            QStringLiteral("vd-lavc-software-fallback")};
}

QString codecListWithout(const QString &codecs, const QStringList &remove)
{
    if (codecs.trimmed() == QLatin1String("all") || remove.isEmpty())
        return codecs;
    QStringList kept;
    for (const QString &part : codecs.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QString codec = part.trimmed();
        if (!codec.isEmpty() && !remove.contains(codec, Qt::CaseInsensitive))
            kept.append(codec);
    }
    return kept.join(QLatin1Char(','));
}

bool isSoftwareGlRenderer(const QByteArray &glRenderer)
{
    static const char *const kSoftware[] = {
        "llvmpipe",                // Mesa (Linux, Qt's opengl32sw.dll on Windows)
        "softpipe",                // Mesa
        "software rasterizer",     // Mesa swrast
        "apple software renderer", // macOS without a usable GPU (VMs)
        "gdi generic",             // Windows' built-in OpenGL 1.1
        "microsoft basic render",  // Windows without a GPU driver
        "swiftshader",
    };
    const QByteArray r = glRenderer.toLower();
    for (const char *name : kSoftware) {
        if (r.contains(name))
            return true;
    }
    return false;
}

// --- HwdecFailureDetector ----------------------------------------------------

void HwdecFailureDetector::fileStarted()
{
    m_sawHardwareError = false;
    m_decided = false;
}

void HwdecFailureDetector::logLine(const QString &prefix, const QString &text)
{
    // vd_lavc.c: "Error while decoding frame (hardware decoding)!" (warn),
    // logged for every frame the hardware decoder fails on, including a
    // frame it decoded but could not copy back.
    if (!m_decided && prefix == QLatin1String("vd")
        && text.contains(QLatin1String("(hardware decoding)")))
        m_sawHardwareError = true;
}

HwdecFailureDetector::Outcome HwdecFailureDetector::hwdecReported(const QString &hwdecCurrent)
{
    if (m_decided)
        return Outcome::None;
    m_decided = true;
    const bool software = hwdecCurrent.isEmpty() || hwdecCurrent == QLatin1String("no");
    if (!software)
        return Outcome::HardwareWorked;
    return m_sawHardwareError ? Outcome::HardwareFailed : Outcome::None;
}

// --- hwdecmemory ---------------------------------------------------------------

namespace hwdecmemory {

namespace {
// A remembered codec: key = codec, value = "<ISO date, UTC> <app version>".
// A suspect adds " <fileId>" to that value.
struct Entry
{
    QDateTime since;
    QString version;
    QString file;   // suspects only
};

Entry parse(const QString &value)
{
    // Split on single spaces: the version may be empty (a test build).
    const QStringList parts = value.split(QLatin1Char(' '));
    if (parts.size() < 2 || parts.at(0).isEmpty())
        return {};
    return {QDateTime::fromString(parts.at(0), Qt::ISODate), parts.at(1), parts.value(2)};
}

bool stillValid(const Entry &e, const QString &appVersion, const QDateTime &now)
{
    return e.since.isValid() && e.version == appVersion && e.since <= now
        && e.since.addDays(kRememberDays) > now;
}

bool usableCodec(const QString &codec)
{
    return !codec.isEmpty() && !codec.contains(QLatin1Char('/')) && !codec.contains(QLatin1Char('\\'));
}

QString stamp(const QString &appVersion, const QDateTime &now)
{
    return now.toUTC().toString(Qt::ISODate) + QLatin1Char(' ') + appVersion;
}

// Keeps the valid entries of `group`, deletes the rest; returns the kept keys.
QStringList prune(QSettings &settings, const char *group, const QString &appVersion,
                  const QDateTime &now)
{
    QStringList kept;
    QStringList stale;
    settings.beginGroup(QLatin1String(group));
    for (const QString &codec : settings.childKeys()) {
        if (stillValid(parse(settings.value(codec).toString()), appVersion, now))
            kept.append(codec);
        else
            stale.append(codec);
    }
    for (const QString &codec : stale)
        settings.remove(codec);
    settings.endGroup();
    kept.sort();
    return kept;
}
} // namespace

QStringList load(QSettings &settings, const QString &appVersion, const QDateTime &now)
{
    if (settings.childGroups().contains(QLatin1String(kLegacyGroup)))
        settings.remove(QLatin1String(kLegacyGroup));
    prune(settings, kSuspectGroup, appVersion, now);
    return prune(settings, kSettingsGroup, appVersion, now);
}

void remember(QSettings &settings, const QString &codec, const QString &appVersion,
              const QDateTime &now)
{
    if (!usableCodec(codec))
        return;
    settings.beginGroup(QLatin1String(kSettingsGroup));
    settings.setValue(codec, stamp(appVersion, now));
    settings.endGroup();
}

bool anySuspect(QSettings &settings)
{
    settings.beginGroup(QLatin1String(kSuspectGroup));
    const bool any = !settings.childKeys().isEmpty();
    settings.endGroup();
    return any;
}

QString fileId(const QString &path)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
}

Result record(QSettings &settings, HwdecFailureDetector::Outcome outcome, const QString &codec,
              const QString &file, const QString &appVersion, const QDateTime &now)
{
    using Outcome = HwdecFailureDetector::Outcome;
    if (outcome == Outcome::None || !usableCodec(codec))
        return Result::Nothing;

    const QString key = QLatin1String(kSuspectGroup) + QLatin1Char('/') + codec;
    if (outcome == Outcome::HardwareWorked) {
        if (!settings.contains(key))
            return Result::Nothing;   // the usual case: no write at all
        settings.remove(key);
        return Result::Cleared;
    }

    // Outcome::HardwareFailed
    const Entry suspect = parse(settings.value(key).toString());
    if (stillValid(suspect, appVersion, now) && !suspect.file.isEmpty()) {
        if (suspect.file == file)
            return Result::FirstFailure;   // the same file again: still one file
        settings.remove(key);
        remember(settings, codec, appVersion, now);
        return Result::Remembered;
    }
    settings.setValue(key, stamp(appVersion, now) + QLatin1Char(' ') + file);
    return Result::FirstFailure;
}

} // namespace hwdecmemory

} // namespace playback
