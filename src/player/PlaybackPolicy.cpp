#include "PlaybackPolicy.h"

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

bool HwdecFailureDetector::hwdecReported(const QString &hwdecCurrent)
{
    if (m_decided)
        return false;
    m_decided = true;
    const bool software = hwdecCurrent.isEmpty() || hwdecCurrent == QLatin1String("no");
    return software && m_sawHardwareError;
}

// --- hwdecmemory ---------------------------------------------------------------

namespace hwdecmemory {

namespace {
// Each entry: key = codec, value = "<ISO date, UTC> <app version>".
struct Entry
{
    QDateTime since;
    QString version;
};

Entry parse(const QString &value)
{
    const qsizetype space = value.indexOf(QLatin1Char(' '));
    if (space <= 0)
        return {};
    return {QDateTime::fromString(value.left(space), Qt::ISODate), value.mid(space + 1)};
}

bool stillValid(const Entry &e, const QString &appVersion, const QDateTime &now)
{
    return e.since.isValid() && e.version == appVersion && e.since <= now
        && e.since.addDays(kRememberDays) > now;
}
} // namespace

QStringList load(QSettings &settings, const QString &appVersion, const QDateTime &now)
{
    QStringList codecs;
    QStringList stale;
    settings.beginGroup(QLatin1String(kSettingsGroup));
    for (const QString &codec : settings.childKeys()) {
        if (stillValid(parse(settings.value(codec).toString()), appVersion, now))
            codecs.append(codec);
        else
            stale.append(codec);
    }
    for (const QString &codec : stale)
        settings.remove(codec);
    settings.endGroup();
    codecs.sort();
    return codecs;
}

void remember(QSettings &settings, const QString &codec, const QString &appVersion,
              const QDateTime &now)
{
    if (codec.isEmpty() || codec.contains(QLatin1Char('/')) || codec.contains(QLatin1Char('\\')))
        return;
    settings.beginGroup(QLatin1String(kSettingsGroup));
    settings.setValue(codec, now.toUTC().toString(Qt::ISODate) + QLatin1Char(' ') + appVersion);
    settings.endGroup();
}

} // namespace hwdecmemory

} // namespace playback
