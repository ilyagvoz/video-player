#include "PlaybackPolicy.h"

#include <algorithm>
#include <array>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QUrl>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif
#ifdef Q_OS_MACOS
#include <unistd.h>
#endif

namespace playback {

QString hwdecOption()
{
#ifdef Q_OS_MACOS
    return QStringLiteral("videotoolbox");
#else
    return QStringLiteral("auto-safe");
#endif
}

bool mayOpen(const QString &path)
{
    const qsizetype end = path.indexOf(QLatin1String("://"));
    if (end < 0)
        return true;   // a file: mpv takes only a name with "://" for a link
    // The whole of what stands before it, as mpv reads it: nothing is taken
    // off (a space) or decoded ("%68ttp"), so what is let through here is
    // what mpv finds there.
    const QStringView scheme = QStringView(path).left(end);
    constexpr std::array kOpened{"file",  "http",  "https", "rtsp", "rtsps", "rtmp", "rtmps",
                                 "rtmpt", "rtmpe", "rtp",   "srtp", "mms",   "mmsh", "mmst", "srt"};
    return std::any_of(kOpened.begin(), kOpened.end(), [scheme](const char *opened) {
        return scheme.compare(QLatin1String(opened), Qt::CaseInsensitive) == 0;
    });
}

QString copyBackHwdec(const QString &hwdec)
{
    // mpv's hwdec is a list, tried in order: each entry in its copy mode.
    QStringList out;
    bool changed = false;
    for (const QString &entry : hwdec.split(QLatin1Char(','))) {
        const QString h = entry.trimmed();
        QString copy = h;
        if (h.isEmpty() || h == QLatin1String("no") || h.contains(QLatin1String("copy")))
            copy = h;
        else if (h == QLatin1String("auto-safe"))
            copy = QStringLiteral("auto-copy-safe");
        else if (h == QLatin1String("auto-unsafe"))
            copy = QStringLiteral("auto-copy-unsafe");
        else if (h == QLatin1String("yes") || h == QLatin1String("auto"))
            copy = QStringLiteral("auto-copy");
        else
            copy = h + QLatin1String("-copy");
        changed = changed || copy != h;
        out << copy;
    }
    return changed ? out.join(QLatin1Char(',')) : hwdec;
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

QStringList builtinScriptOffOptions()
{
    return {QStringLiteral("load-stats-overlay"), QStringLiteral("load-osd-console"),
            QStringLiteral("load-console"), QStringLiteral("load-commands"),
            QStringLiteral("load-auto-profiles"), QStringLiteral("load-select"),
            QStringLiteral("load-positioning"), QStringLiteral("load-context-menu")};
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

QString untaggedHdr10Filter(const QVariantMap &decoderParams, bool dolbyVision)
{
    if (dolbyVision)
        return {};
    const auto untagged = [&](const char *key) {
        const QString v = decoderParams.value(QLatin1String(key)).toString();
        return v.isEmpty() || v == QLatin1String("auto");
    };
    if (decoderParams.isEmpty() || !untagged("gamma"))
        return {};
    // HDR data: the mastering display's peak, or the brightest pixel's.
    const bool hdrData = decoderParams.value(QStringLiteral("max-luma")).toDouble() > 0
                         || decoderParams.value(QStringLiteral("max-cll")).toDouble() > 0;
    if (!hdrData)
        return {};
    QString filter = QStringLiteral("format=gamma=pq");
    if (untagged("primaries"))
        filter += QStringLiteral(":primaries=bt.2020");
    if (untagged("colormatrix"))
        filter += QStringLiteral(":colormatrix=bt.2020-ncl");
    // mpv forgets a file's HDR data when a filter changes its transfer, so
    // the filter carries it on; without it, tone mapping assumes the
    // brightest possible master and shows the picture too dark.
    static const struct { const char *param, *option; } kHdrData[] = {
        {"min-luma", "min-luma"}, {"max-luma", "max-luma"},
        {"max-cll", "max_cll"}, {"max-fall", "max_fall"}};
    // mpv takes 0 to 10000 nits and refuses the whole filter past that;
    // some files carry bogus light levels (65535), so cap them.
    for (const auto &d : kHdrData) {
        const double v = std::min(decoderParams.value(QLatin1String(d.param)).toDouble(), 10000.0);
        if (v > 0)
            filter += QLatin1Char(':') + QLatin1String(d.option) + QLatin1Char('=') + QString::number(v, 'g', 7);
    }
    return filter;
}

bool formatFilterTakesHdrData(const QString &mpvVersion)
{
    static const QRegularExpression kVersion(QStringLiteral("(\\d+)\\.(\\d+)"));
    const QRegularExpressionMatch v = kVersion.match(mpvVersion);
    return !(v.hasMatch() && v.captured(1).toInt() == 0 && v.captured(2).toInt() < 41);
}

QVariantMap mpvFilterEntry(const QString &filter)
{
    const qsizetype eq = filter.indexOf(QLatin1Char('='));
    const QString name = eq < 0 ? filter : filter.left(eq);
    if (name.isEmpty())
        return {};
    QVariantMap params;
    if (eq >= 0) {
        for (const QString &pair : filter.mid(eq + 1).split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
            const qsizetype at = pair.indexOf(QLatin1Char('='));
            if (at > 0)
                params.insert(pair.left(at), pair.mid(at + 1));
        }
    }
    return {{QStringLiteral("name"), name}, {QStringLiteral("params"), params}};
}

QString keepCroppedShapeOptions(const QVariantMap &params, const QString &frameSize)
{
    static const QRegularExpression kCrop(QStringLiteral("^(\\d+)x(\\d+)(?:[+-]\\d+[+-]\\d+)?$"));
    const QRegularExpressionMatch m = kCrop.match(frameSize.trimmed());
    if (!m.hasMatch())
        return {};
    const qint64 cutW = m.captured(1).toLongLong(), cutH = m.captured(2).toLongLong();
    const auto number = [&](const char *key, qint64 otherwise) {
        const QVariant v = params.value(QLatin1String(key));
        return v.isValid() ? v.toLongLong() : otherwise;
    };
    const qint64 w = number("w", 0), h = number("h", 0);
    const qint64 dw = number("dw", w), dh = number("dh", h);
    const qint64 cropW = number("crop-w", w), cropH = number("crop-h", h);
    if (cutW <= 0 || cutH <= 0 || dw <= 0 || dh <= 0 || cropW <= 0 || cropH <= 0)
        return {};
    // The pixels' shape (width over height): the display size over the
    // part the crop mark shows.
    const double pixel = double(dw) * double(cropH) / (double(dh) * double(cropW));
    qint64 outW = cutW, outH = cutH;
    if (pixel >= 1.0)
        outW = qMax<qint64>(1, qRound64(double(cutW) * pixel));
    else
        outH = qMax<qint64>(1, qRound64(double(cutH) / pixel));
    return QStringLiteral(":dw=%1:dh=%2").arg(outW).arg(outH);
}

QString untaggedHdr10Shape(const QVariantMap &videoParams, const QVariantList &filters, const QString &videoCrop)
{
    const auto number = [&](const char *key) {
        return videoParams.value(QLatin1String(key)).toLongLong();
    };
    const qint64 w = number("w"), h = number("h");
    if (w <= 0 || h <= 0)
        return {};
    for (const QVariant &entry : filters) {
        const QVariantMap map = entry.toMap();
        if (map.value(QStringLiteral("name")).toString() != QLatin1String("lavfi-crop"))
            continue;
        // A container's crop cuts each frame (ContainerCrop.h): the frame
        // the colours see is the cut's size, "[min(W,iw)]" by "[min(H,ih)]",
        // or failing that the part mpv is told to show of it (video-crop).
        static const QRegularExpression kFirstNumber(QStringLiteral("(\\d+)"));
        const QVariantMap params = map.value(QStringLiteral("params")).toMap();
        const QRegularExpressionMatch cw = kFirstNumber.match(params.value(QStringLiteral("w")).toString());
        const QRegularExpressionMatch ch = kFirstNumber.match(params.value(QStringLiteral("h")).toString());
        if (cw.hasMatch() && ch.hasMatch()) {
            const qint64 cutW = std::min(w, cw.captured(1).toLongLong()), cutH = std::min(h, ch.captured(1).toLongLong());
            return keepCroppedShapeOptions(videoParams, QStringLiteral("%1x%2").arg(cutW).arg(cutH));
        }
        return keepCroppedShapeOptions(videoParams, videoCrop);
    }
    // No cut: a crop mark on the frames (a Matroska crop mpv applies
    // itself) still makes the format filter work the shape out from the
    // marked part alone; the whole frame's shape is stated instead.
    const QVariant cropW = videoParams.value(QStringLiteral("crop-w")), cropH = videoParams.value(QStringLiteral("crop-h"));
    const bool marked = cropW.isValid() && cropH.isValid() && (cropW.toLongLong() != w || cropH.toLongLong() != h);
    return marked ? keepCroppedShapeOptions(videoParams, QStringLiteral("%1x%2").arg(w).arg(h)) : QString();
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

namespace mac {

long caseSensitivity(const QString &path)
{
#ifdef Q_OS_MACOS
    // _PC_CASE_SENSITIVE is Darwin's own name (in <unistd.h>): 1 on a
    // case-sensitive disk, 0 on one that ignores case. No #ifdef around it:
    // a Mac build without it must fail, not quietly stop asking.
    return pathconf(QFile::encodeName(path).constData(), _PC_CASE_SENSITIVE);
#else
    Q_UNUSED(path);
    return -1;
#endif
}

QString pathKey(const QString &canonicalPath, long caseSensitive)
{
    // The usual Mac disks ignore case and the Unicode form of a name (an
    // accented letter as one character or two). A disk formatted
    // case-sensitive keeps both apart: there "a.mp4" and "A.mp4" can be two
    // files. Unknown (the file is gone): as the usual disks.
    if (caseSensitive != 1)
        return canonicalPath.normalized(QString::NormalizationForm_C).toCaseFolded();
    return canonicalPath;
}

QString withoutDataVolume(const QString &canonicalPath, const QString &dataRoot, const QString &root)
{
#ifdef Q_OS_UNIX
    const QString prefix = dataRoot + QLatin1Char('/');
    if (!canonicalPath.startsWith(prefix))
        return canonicalPath;
    const QString shorter = root + canonicalPath.mid(dataRoot.size());
    struct stat viaData;
    struct stat viaRoot;
    if (::stat(QFile::encodeName(canonicalPath).constData(), &viaData) != 0
        || ::stat(QFile::encodeName(shorter).constData(), &viaRoot) != 0)
        return canonicalPath;   // gone, or no such shorter path
    if (viaData.st_dev != viaRoot.st_dev || viaData.st_ino != viaRoot.st_ino)
        return canonicalPath;   // another file of the same name
    return shorter;
#else
    Q_UNUSED(dataRoot);
    Q_UNUSED(root);
    return canonicalPath;
#endif
}

QString key(const QString &canonicalPath, CaseQuery askCase)
{
    const QString path = withoutDataVolume(canonicalPath);
    return pathKey(path, askCase(path));
}

} // namespace mac

// One spelling for every path that reaches the same local file.
QString localFileKey(const QString &path, mac::CaseQuery askCase,
                     windowspaths::FinalPathQuery askWindows)
{
    const QFileInfo info(path);
    QString canonical;
#ifdef Q_OS_WIN
    // The path Windows itself gives for the open file: links and junctions
    // resolved, long names (not 8.3 ones) in their real case, a mapped
    // network drive as its \\server\share path. Opened by its long-path form,
    // so a path of 260 characters or more is found too.
    canonical = windowspaths::finalPath(info.absoluteFilePath(), askWindows);
#endif
    if (canonical.isEmpty())
        canonical = info.canonicalFilePath();
    if (canonical.isEmpty())   // gone since it was opened: the cleaned path
        canonical = QDir::cleanPath(info.absoluteFilePath());
#if defined(Q_OS_WIN)
    // Its disks ignore case.
    canonical = canonical.toCaseFolded();
#elif defined(Q_OS_MACOS)
    canonical = mac::key(canonical, askCase);
#endif
#ifndef Q_OS_MACOS
    Q_UNUSED(askCase);
#endif
#ifndef Q_OS_WIN
    Q_UNUSED(askWindows);
#endif
    return canonical;
}

QString fileId(const QString &path)
{
    // The same test for "a URL, not a file" as the playlist's.
    const QUrl url(path);
    QString key = path;
    if (url.isLocalFile())
        key = localFileKey(url.toLocalFile());
    else if (!(url.isValid() && url.scheme().size() > 1))
        key = localFileKey(path);
    return QString::fromLatin1(
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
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
