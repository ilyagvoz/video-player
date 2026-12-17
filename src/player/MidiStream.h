#pragma once

#include <QByteArray>
#include <QString>

struct mpv_handle;

/// MIDI music files (.mid, .midi, .kar, .rmi, .smf) with sound.
///
/// A MIDI file holds notes, not recorded sound, and mpv (FFmpeg) has no
/// synthesizer. So the app plays the notes itself: TinySoundFont (MIT,
/// src/third_party/tinysoundfont) plays them with the instruments of the
/// TimGM6mb General MIDI SoundFont (GPL-2.0, resources/soundfonts), and the
/// sound goes to mpv as an ordinary 16-bit stereo WAV stream through a
/// stream protocol of our own (mpv's stream_cb API, "vpmidi://").
///
/// Nothing is rendered ahead: the WAV is made as mpv reads it, so opening
/// is instant and memory stays small whatever the song's length. Its size
/// (the length on the seek bar) is known up front from the notes' times.
/// A seek starts the song again silently at the new time: every instrument,
/// volume and pedal change before it is applied, and notes start from there
/// (a note held across the seek point is not heard, as in most MIDI
/// players). Volume, pause, the seek bar and the playlist work as for any
/// audio file, since mpv plays a WAV.
namespace midi {

/// Sound format of the stream.
constexpr int kSampleRate = 44100;
constexpr int kChannels = 2;
/// Silence added after the last note so its release rings out.
constexpr int kTailMs = 1000;

/// File name of the instrument set the installers carry.
QString soundFontFileName();

/// True for the file names of MIDI music (.mid, .midi, .kar, .rmi, .smf).
bool isMidiFileName(const QString &path);

/// Where the instrument set is: $VP_SOUNDFONT if set, else beside the
/// executable (Windows, Linux builds), else in the app bundle's Resources
/// (macOS), else a system copy of TimGM6mb (Linux packages). Empty if none.
QString findSoundFont();

/// True when the last MIDI file found no instrument set it could load (none
/// found, or the file is not a SoundFont): MIDI can't play until it is back.
bool soundFontUnusable();

/// Registers the "vpmidi" protocol on this mpv core (call once, from the
/// thread that owns it; the instrument set is looked for now and loaded at
/// the first MIDI file). False if libmpv refused.
bool registerProtocol(mpv_handle *mpv);

/// The URL to hand mpv's loadfile for the MIDI file at `path`.
QString streamUrl(const QString &path);

/// What can be known of a MIDI file without playing it.
struct SongInfo {
    bool ok = false;      ///< it parsed as a MIDI file with at least one note
    int notes = 0;
    qint64 lengthMs = 0;  ///< to the last event, without the tail
};
/// The MIDI data of a .mid/.kar file, or of the "data" chunk of an .rmi
/// (RIFF RMID) file. Empty if `bytes` is neither.
QByteArray midiData(const QByteArray &bytes);
SongInfo songInfo(const QByteArray &bytes);

/// Renders the whole song as interleaved 16-bit stereo samples, with the
/// tail (for tests: the same synthesizer and settings as the stream). Empty
/// if the song or the instrument set can't be loaded.
QByteArray renderAll(const QByteArray &bytes, const QString &soundFontPath);

} // namespace midi
