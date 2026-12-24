#pragma once

#include <QSet>
#include <QString>
#include <QVariantList>

/// A sound track the engine can decode, when the one it would choose isn't.
///
/// Newer iPhones film spatial audio: Apple's APAC sound track beside a plain
/// stereo AAC one, the same sound. Apple's own players play the stereo one
/// where they can't play APAC (TN3177), but no FFmpeg decodes APAC (8.0,
/// the Mac's and the Windows builds'; FFmpeg's master names it apple_apac
/// since June 2026 and still has no decoder), and some iPhone 17 videos
/// have the APAC track first and marked default, the stereo one after it
/// (mpv issue 18581, Immich issue 30511). mpv chooses its sound track
/// before it tries a decoder for it, so it chose APAC: mpv 0.41 and older
/// (Linux) then played the picture with no sound, and a Voice Memos
/// recording laid out that way, sound alone, not at all ("no picture or
/// sound that this player can decode"). mpv 0.42 (the Mac's and Windows'
/// libmpv) tries the next track once a decoder has failed to start.
///
/// Before mpv chooses (its "on_preloaded" hook, LocalStreams.h, OnLoad),
/// the player passes over the sound tracks mpv has no decoder for, whatever
/// their codec: where mpv would choose one of those and another can be
/// decoded, that other plays (mpv's "aid", for this file only), the one
/// mpv would choose among those that can. Every other file is left as mpv
/// chooses.
namespace soundchoice {

/// Whether mpv has a decoder for `track` (an entry of its "track-list"):
/// its codec, as mpv names it, is among `decoders`, the codecs of mpv's
/// "decoder-list". A codec FFmpeg doesn't know at all has no name ("", or
/// no "codec" entry): never.
bool canDecode(const QVariantMap &track, const QSet<QString> &decoders);

/// The sound track mpv would choose from `tracks` (its "track-list", as a
/// list of maps, before it chooses), in the order told below; empty where
/// there is none, or where a track belongs to a program.
QVariantMap chosen(const QVariantList &tracks);

/// Whether sound track `id` can be chosen for mpv though the viewer asks for
/// languages (`asked`, mpv's "alang": none, or a list with commas): no other
/// sound track has one of them that comes before this one's, or in its place.
bool languageAllows(const QVariantList &tracks, qint64 id, const QString &asked);

/// The id of the sound track to play in place of the one mpv would choose
/// from `tracks` (its "track-list", as a list of maps, before it chooses),
/// or 0 to leave the choice to mpv: where mpv would choose a sound track
/// it has no decoder for (canDecode()) and another has one. mpv's own
/// order, as it chooses with no language asked for: a track from a file of
/// its own (audio-files) first, then one marked default, then one not
/// marked dependent, then the lowest id. 0 also where `decoders` is empty
/// (the list can't be read: nothing is known), and where a track belongs
/// to a program (MPEG-TS): mpv then prefers the picture's program, which
/// isn't known yet.
qint64 playableInstead(const QVariantList &tracks, const QSet<QString> &decoders);

/// The codecs of mpv's "decoder-list" (a list of maps).
QSet<QString> decoderCodecs(const QVariantList &decoderList);

/// Whether a file that has loaded plays none of its sound because mpv can
/// decode none of it: `tracks` (mpv's "track-list" once it has chosen)
/// has sound tracks, none of them selected (mpv deselects one whose
/// decoder failed), and mpv has no decoder for any of them (canDecode()).
/// A sound track that can be decoded but didn't play (the sound device
/// failed) is not this.
bool noSoundDecodable(const QVariantList &tracks, const QSet<QString> &decoders);

/// Whether `tracks` (as above) has sound tracks and none of them is
/// selected: the question noSoundDecodable() answers is worth asking.
bool soundUnplayed(const QVariantList &tracks);

} // namespace soundchoice
