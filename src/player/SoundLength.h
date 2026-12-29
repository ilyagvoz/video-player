#pragma once

#include <QString>

#include <functional>
#include <optional>

/// How much of a song is there, for the kinds of sound file whose header,
/// or whose reader's guess, is all that FFmpeg goes by (see
/// docs/seeking.md). A download or copy that stopped part-way keeps its
/// header: a FLAC, APE, WavPack, TTA, AIFF, AU, DSF or WAV song then
/// showed its whole length, a click past the cut ended it, and nothing said
/// that it is cut short. Other files state no length at all. (MP3s have
/// their own count, medialength::countMpegAudio().)
namespace soundlength {

struct Count
{
    double seconds = 0;   ///< how long the sound lasts that is there
    /// The length the header states, if the file ends before all of that
    /// sound: -1 if it states none, or the file is whole.
    double claimedSeconds = -1;
    /// With claimedSeconds: the size the file has once all of the sound is
    /// there, or -1 where the header doesn't say it (FLAC, WavPack, old APE).
    qint64 wholeBytes = -1;
    /// The file states no length: `seconds` is all there is to go by (raw
    /// AAC, whose length FFmpeg guesses from its first frames' bitrate; a
    /// FLAC or WavPack written to a pipe, whose length is how far mpv has
    /// read). Whether more of it is still to come can't be told from it.
    bool unstated = false;
    /// The file is whole, but its header states a longer time than its sound
    /// lasts (WMA): `seconds` is right, and nothing is missing.
    bool misstated = false;
};

/// True for the formats (mpv's file-format) that count() knows: "flac",
/// "ape", "wv", "tta", "aiff", "au", "dsf", "wav", "aac" and "asf".
bool counts(const QString &format);

/// The count for the file at `path`, of mpv's file-format `format`:
/// - WAV, AIFF, AU, DSF: the sound's bytes last alike, so the part of those
///   its header states that is there. A size never filled in (written to a
///   pipe) states nothing.
/// - APE, TTA: the frames before the file's end, by its own table of where
///   each starts. APE's last one, up to 27 s long, plays as far as it is
///   there, and counts so.
/// - FLAC, WavPack: the last whole frame's own number, looked for from the
///   file's end (kTailBytes at most), less the first's.
/// - Raw AAC: its frames, one by one, which reads the whole file.
/// - WMA: where its last piece of sound ends, by the times in the file's last
///   packets, for a whole file whose header states over a second more (cut
///   from a longer song, its header kept): 0:59 for 7 s of sound. Nothing
///   for one that a download or copy cut short, or with a picture.
/// Nothing for other formats, a damaged file, or one it can't tell the
/// length of. Asks `goOn` as it reads, at least at each 64 KB, and stops
/// (nothing) when it says no. Call it off the GUI thread.
std::optional<Count> count(const QString &format, const QString &path, const std::function<bool()> &goOn = {});

/// How far back from a file's end the last frame of a FLAC or WavPack is
/// looked for: twice the biggest frame of either.
constexpr qint64 kTailBytes = 4 * 1024 * 1024;

} // namespace soundlength
