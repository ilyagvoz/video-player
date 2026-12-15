#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVariantList>

class QIODevice;

/// All the channels of IAMF surround sound, not its front pair alone.
///
/// IAMF (Immersive Audio Model and Formats: the sound of AV1 streaming,
/// YouTube's and Android's 3D audio, raw .iamf or in an MP4) codes a
/// surround mix as one "audio element" whose channels are split among
/// several Opus (or AAC, FLAC, PCM) "sub-streams": a 5.1 mix as the front
/// pair, the surround pair, the centre and the LFE. FFmpeg reads each
/// sub-stream as a track of its own and has no IAMF renderer that puts them
/// back together (FFmpeg 8.0, the Mac's, and FFmpeg's master of December
/// 2026, the Windows build's), and nor has mpv (0.41, and the commit the
/// Mac and Windows builds take): mpv plays the first track alone, so a 5.1
/// file played its front left and right and nothing else, its dialogue
/// (the centre), surround and LFE never heard.
///
/// The player joins the sub-streams back into one sound of all its
/// channels: an mpv "complex" filter (lavfi-complex) built from the file's
/// IAMF descriptors, which say which channel each sub-stream carries
/// (graphFor()). mpv then plays every channel on a surround system, and
/// mixes them down to the speakers there are (stereo: the centre and the
/// surrounds go into left and right) as it does any surround file. Set as
/// the file opens, before its sound starts (LocalStreams.h, OnLoad).
///
/// Only what can be put together exactly: one audio element made of
/// loudspeaker channels, in its first ("base") layer, which IAMF makes a
/// whole mix of the element at that layout (a scalable element's further
/// layers add channels that must be "demixed" from it, which needs an IAMF
/// decoder). A file of more than one audio element, of ambisonics (a scene
/// element), or whose base layer is one sub-stream plays as before: its
/// first sub-stream, which is a whole mix (stereo, mono, binaural), or the
/// ambisonics' first channel.
namespace iamfmix {

/// The base layer of the one audio element of a file's IAMF descriptors.
struct Layout {
    /// Each sub-stream's channels in turn, as FFmpeg names them (FL FR SL
    /// SR FC LFE for 5.1): two for a coupled (stereo) sub-stream, one for
    /// the others, which follow the coupled ones. Empty: nothing to join.
    QStringList channels;
    int substreams = 0;   ///< in the base layer
    int coupled = 0;      ///< of them, the stereo ones, which come first
    /// In the whole element, every layer: a scalable element's further
    /// layers have sub-streams (and so tracks) of their own, after the base
    /// layer's. Never fewer than `substreams`.
    int total = 0;
    /// The base layer's output gain (IAMF 1.1, 3.6.2, output_gain_flags and
    /// output_gain), in dB: the level its encoder asks the decoder to give
    /// back to some channels, which it made quieter (as a mix of the
    /// further layers' channels, so as not to clip). 0 where there is none,
    /// and for an element of one layer, which the spec forbids to carry one
    /// and the reference decoder plays without it.
    double gainDb = 0;
    /// The channels that take `gainDb`, as FFmpeg names them, in the
    /// layout's order: those of output_gain_flags that the layout has, as
    /// the reference decoder (AOM's libiamf) reads the flags. Empty where
    /// there is no gain.
    QStringList gainChannels;

    bool isEmpty() const { return channels.isEmpty(); }
};

/// The layout of IAMF descriptor OBUs (IA sequence header, codec configs,
/// audio elements, mix presentations), as they open a raw IAMF file or
/// fill an MP4's IAMF configuration box ("iacb"). Empty where the base layer
/// is a single sub-stream, where there is not exactly one audio element, or
/// it isn't made of loudspeaker channels, or the descriptors can't be read.
Layout layoutOfDescriptors(const QByteArray &obus);

/// The layout of the IAMF sound in `file`: raw IAMF (its descriptors at its
/// start) or an MP4 / QuickTime file with an IAMF sound track. Reads the
/// descriptors (raw), or the top-level box headers and the movie box, as
/// mpv has just done; nothing of the media. Empty for anything else.
Layout layoutOf(QIODevice &file);

/// layoutOf() the file at `path`; empty if it can't be read. Can take as
/// long as the drive does: never call it on the window's thread.
Layout layoutOfFile(const QString &path);

/// Whether a file of this name may hold IAMF sound: raw .iamf, or the MP4
/// family (.mp4 .m4a .m4v .mov .qt .3gp .3g2).
bool mayHoldIamf(const QString &path);

/// Whether mpv's track list `tracks` (its "track-list", as a list of maps)
/// shows sound split among tracks, some of which mpv marks as dependent (an
/// IAMF audio element's sub-streams, mpv 0.41 and later): only then is the
/// file worth a look for its layout.
bool hasSplitSound(const QVariantList &tracks);

/// The lavfi-complex graph that joins the sub-streams of `layout`, as mpv
/// lists them in `tracks`, into one sound of all their channels: for 5.1,
/// "[aid1][aid2][aid3][aid4]join=inputs=4:channel_layout=FL+FR+FC+LFE+SL+SR:
/// map=0.0-FL|0.1-FR|1.0-SL|1.1-SR|2.0-FC|3.0-LFE[ao]". The element's
/// tracks are the one run of consecutive sound tracks, as many as all its
/// sub-streams (`total`), that holds every track mpv marks dependent and
/// whose first ones, the base layer's, have the layout's channels (the
/// coupled ones two, the rest one); those first ones are joined, and a
/// scalable element's further layers left out. Where the layout has an
/// output gain, each sub-stream with a channel that takes it passes through
/// a filter that gives it the gain first, in floating point (nothing clips
/// there): "volume" where all its channels take it, "pan" where only one of
/// a pair does; every other graph is as without the gain. Empty, and the file plays as
/// mpv chooses, where no run or more than one fits: a graph that names a
/// track mpv lacks would stop the file playing.
QString graphFor(const Layout &layout, const QVariantList &tracks);

} // namespace iamfmix
