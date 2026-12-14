#include "ui/MediaKeysSystem.h"

// macOS: MPRemoteCommandCenter and MPNowPlayingInfoCenter. The Mac keeps the
// keyboard's media keys (F7-F9, the Touch Bar, AirPods and other headsets)
// for the app that is "now playing", whichever app is in front, and shows
// that app's file in Control Center's Now Playing and the menu bar. An app
// becomes it by giving the commands targets and saying what it plays
// (MPNowPlayingInfoCenter's playbackState, which apps that play through
// Core Audio, as mpv does, must set themselves). The window never sees these
// keys as key events.
//
// libmpv's own Now Playing support is left out of its build
// (-Dmacos-media-player=disabled, packaging/macos/build-libmpv.sh): it would
// skip within mpv's own playlist, not the app's.

#import <MediaPlayer/MediaPlayer.h>

namespace mediakeys {
namespace {

class MacBackend : public Backend
{
public:
    MacBackend()
    {
        MPRemoteCommandCenter *center = [MPRemoteCommandCenter sharedCommandCenter];
        const auto target = [this](MPRemoteCommand *command, Command what) {
            command.enabled = NO;
            return [command addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent *) {
                pressed(what);
                return MPRemoteCommandHandlerStatusSuccess;
            }];
        };
        m_play = target(center.playCommand, Command::Play);
        m_pause = target(center.pauseCommand, Command::Pause);
        m_toggle = target(center.togglePlayPauseCommand, Command::PlayPause);
        m_next = target(center.nextTrackCommand, Command::Next);
        m_previous = target(center.previousTrackCommand, Command::Previous);
    }

    ~MacBackend() override
    {
        MPRemoteCommandCenter *center = [MPRemoteCommandCenter sharedCommandCenter];
        [center.playCommand removeTarget:m_play];
        [center.pauseCommand removeTarget:m_pause];
        [center.togglePlayPauseCommand removeTarget:m_toggle];
        [center.nextTrackCommand removeTarget:m_next];
        [center.previousTrackCommand removeTarget:m_previous];
        MPNowPlayingInfoCenter *info = [MPNowPlayingInfoCenter defaultCenter];
        info.nowPlayingInfo = nil;
        info.playbackState = MPNowPlayingPlaybackStateStopped;
    }

    void show(const NowPlaying &state) override
    {
        MPRemoteCommandCenter *center = [MPRemoteCommandCenter sharedCommandCenter];
        center.playCommand.enabled = state.canPlay;
        center.togglePlayPauseCommand.enabled = state.canPlay;
        center.pauseCommand.enabled = state.loaded;
        center.nextTrackCommand.enabled = state.hasNext;
        center.previousTrackCommand.enabled = state.hasPrevious;

        MPNowPlayingInfoCenter *info = [MPNowPlayingInfoCenter defaultCenter];
        if (!state.loaded) {
            info.nowPlayingInfo = nil;
            info.playbackState = MPNowPlayingPlaybackStateStopped;
            return;
        }
        info.nowPlayingInfo = @{
            MPMediaItemPropertyTitle: state.title.toNSString(),
            MPMediaItemPropertyPlaybackDuration: @(state.duration),
            MPNowPlayingInfoPropertyElapsedPlaybackTime: @(state.position),
            MPNowPlayingInfoPropertyPlaybackRate: @(state.playing ? 1.0 : 0.0),
            MPNowPlayingInfoPropertyMediaType:
                @(state.video ? MPNowPlayingInfoMediaTypeVideo : MPNowPlayingInfoMediaTypeAudio),
        };
        info.playbackState = state.playing ? MPNowPlayingPlaybackStatePlaying : MPNowPlayingPlaybackStatePaused;
    }

    QVariantMap systemView() const override
    {
        QVariantMap view;
        MPNowPlayingInfoCenter *info = [MPNowPlayingInfoCenter defaultCenter];
        NSString *title = info.nowPlayingInfo[MPMediaItemPropertyTitle];
        if (title)
            view.insert(QStringLiteral("title"), QString::fromNSString(title));
        switch (info.playbackState) {
        case MPNowPlayingPlaybackStatePlaying: view.insert(QStringLiteral("status"), QStringLiteral("playing")); break;
        case MPNowPlayingPlaybackStatePaused: view.insert(QStringLiteral("status"), QStringLiteral("paused")); break;
        default: view.insert(QStringLiteral("status"), QStringLiteral("stopped")); break;
        }
        MPRemoteCommandCenter *center = [MPRemoteCommandCenter sharedCommandCenter];
        view.insert(QStringLiteral("play"), bool(center.playCommand.enabled));
        view.insert(QStringLiteral("pause"), bool(center.pauseCommand.enabled));
        view.insert(QStringLiteral("next"), bool(center.nextTrackCommand.enabled));
        view.insert(QStringLiteral("previous"), bool(center.previousTrackCommand.enabled));
        return view;
    }

private:
    id m_play = nil;
    id m_pause = nil;
    id m_toggle = nil;
    id m_next = nil;
    id m_previous = nil;
};

} // namespace

std::unique_ptr<Backend> makeSystemBackend(WId)
{
    return std::make_unique<MacBackend>();
}

const char *systemName()
{
    return "macos";
}

} // namespace mediakeys
