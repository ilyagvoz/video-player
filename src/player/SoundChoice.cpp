#include "SoundChoice.h"

#include <QLocale>
#include <QStringList>
#include <QVariantMap>

#include <algorithm>

namespace soundchoice {

namespace {

bool flag(const QVariantMap &track, const char *key)
{
    return track.value(QLatin1String(key)).toBool();
}

// Whether mpv prefers sound track `a` to `b` (its compare_track(), in
// player/loadfile.c, for sound with no language asked for).
bool preferred(const QVariantMap &a, const QVariantMap &b)
{
    if (flag(a, "external") != flag(b, "external"))
        return flag(a, "external");
    if (flag(a, "default") != flag(b, "default"))
        return flag(a, "default");
    if (flag(a, "dependent") != flag(b, "dependent"))
        return !flag(a, "dependent");
    return a.value(QStringLiteral("id")).toLongLong() < b.value(QStringLiteral("id")).toLongLong();
}

} // namespace

bool canDecode(const QVariantMap &track, const QSet<QString> &decoders)
{
    const QString codec = track.value(QStringLiteral("codec")).toString();
    return !codec.isEmpty() && decoders.contains(codec);
}

QVariantMap chosen(const QVariantList &tracks)
{
    QVariantMap first;
    for (const QVariant &t : tracks) {
        const QVariantMap track = t.toMap();
        if (track.contains(QStringLiteral("program-id")))
            return {};
        if (track.value(QStringLiteral("type")).toString() == QLatin1String("audio")
            && (first.isEmpty() || preferred(track, first)))
            first = track;
    }
    return first;
}

bool languageAllows(const QVariantList &tracks, qint64 id, const QString &asked)
{
    // As mpv has it: "en", "eng" and "en-GB" are one language.
    const QStringList languages = asked.split(QLatin1Char(','), Qt::SkipEmptyParts);
    const auto place = [&languages](const QString &language) {
        const auto main = [](const QString &tag) { return QLocale::codeToLanguage(tag.section(QLatin1Char('-'), 0, 0)); };
        qsizetype i = 0;
        while (i < languages.size() && languages[i] != language
               && (main(language) == QLocale::AnyLanguage || main(languages[i]) != main(language)))
            ++i;
        return i;
    };
    QString language;
    QStringList others;
    for (const QVariant &t : tracks) {
        const QVariantMap track = t.toMap();
        if (track.value(QStringLiteral("type")).toString() != QLatin1String("audio"))
            continue;
        const QString spoken = track.value(QStringLiteral("lang")).toString();
        if (track.value(QStringLiteral("id")).toLongLong() == id)
            language = spoken;
        else
            others << spoken;
    }
    return std::none_of(others.cbegin(), others.cend(), [&](const QString &other) {
        return other != language && place(other) < languages.size() && place(other) <= place(language);
    });
}

qint64 playableInstead(const QVariantList &tracks, const QSet<QString> &decoders)
{
    if (decoders.isEmpty())
        return 0;
    const QVariantMap *first = nullptr;      // mpv's choice
    const QVariantMap *playable = nullptr;   // mpv's choice among those it can decode
    QList<QVariantMap> sound;
    for (const QVariant &t : tracks) {
        const QVariantMap track = t.toMap();
        if (track.contains(QStringLiteral("program-id")))
            return 0;
        if (track.value(QStringLiteral("type")).toString() == QLatin1String("audio"))
            sound << track;
    }
    for (const QVariantMap &track : sound) {
        if (!first || preferred(track, *first))
            first = &track;
        if (canDecode(track, decoders) && (!playable || preferred(track, *playable)))
            playable = &track;
    }
    if (!first || !playable || canDecode(*first, decoders))
        return 0;
    return playable->value(QStringLiteral("id")).toLongLong();
}

QSet<QString> decoderCodecs(const QVariantList &decoderList)
{
    QSet<QString> codecs;
    for (const QVariant &d : decoderList) {
        const QString codec = d.toMap().value(QStringLiteral("codec")).toString();
        if (!codec.isEmpty())
            codecs.insert(codec);
    }
    return codecs;
}

bool soundUnplayed(const QVariantList &tracks)
{
    bool sound = false;
    for (const QVariant &t : tracks) {
        const QVariantMap track = t.toMap();
        if (track.value(QStringLiteral("type")).toString() != QLatin1String("audio"))
            continue;
        if (flag(track, "selected"))
            return false;
        sound = true;
    }
    return sound;
}

bool noSoundDecodable(const QVariantList &tracks, const QSet<QString> &decoders)
{
    if (decoders.isEmpty() || !soundUnplayed(tracks))
        return false;
    for (const QVariant &t : tracks) {
        const QVariantMap track = t.toMap();
        if (track.value(QStringLiteral("type")).toString() == QLatin1String("audio") && canDecode(track, decoders))
            return false;
    }
    return true;
}

} // namespace soundchoice
