// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "CoreSession.hpp"

#include <juce_core/juce_core.h>

#include "../api/magda_api_live.hpp"
#include "../api/timeline_api_attach.hpp"
#include "../audio/transport/AbletonLinkSession.hpp"
#include "../audio/transport/MidiClockFollower.hpp"
#include "../core/ModulatorEngine.hpp"
#include "../core/SelectionManager.hpp"
#include "../core/TrackManager.hpp"
#include "../core/UserAlert.hpp"
#include "../ui/state/TimelineController.hpp"
#include "../ui/state/TimelineEvents.hpp"
#include "AppServices.hpp"
#include "AudioEngine.hpp"
#include "PlaybackPositionTimer.hpp"

namespace magda {

CoreSession::CoreSession(AudioEngine& engine, MagdaApiLive& api) : engine_(engine), api_(api) {
    // What MainView's constructor does before it builds a component.
    app_services::bringUpSession();

    // What MainComponent's does: routing operations reach the engine through the manager.
    TrackManager::getInstance().setAudioEngine(&engine_);

    // The observer pattern of the window, without the window: API -> TimelineController -> engine.
    timeline_ = std::make_unique<TimelineController>();
    timeline_->addAudioEngineListener(&engine_);
    timeline_->setTempoMap(engine_.tempoMap());
    attachTimelineToApi(api_, *timeline_, engine_);

    // The window turns these into a toast and a dialog; with no window they go to the log,
    // which is where a front end's user is sent for what the API's own errors do not say.
    setUserAlertHandler(
        [](const juce::String& message) { juce::Logger::writeToLog("[alert] " + message); });
    setPluginLoadFailureHandler([](const juce::String& plugin, const juce::String& reason) {
        juce::Logger::writeToLog("[alert] Plug-in failed to load: " + plugin + ": " + reason);
    });
}

CoreSession::~CoreSession() {
    // Link's session lets the engine go itself; the follower is let go of here.
    if (clockFollower_ != nullptr && clockFollower_->isEnabled())
        engine_.setPhaseSource(nullptr);
    clockFollower_.reset();
    linkSession_.reset();

    if (positionTimer_ != nullptr) {
        positionTimer_->stop();
        positionTimer_.reset();
    }

    setUserAlertHandler(nullptr);
    setPluginLoadFailureHandler(nullptr);

    detachTimelineFromApi(api_);
    timeline_->removeAudioEngineListener(&engine_);
    timeline_.reset();
}

void CoreSession::start() {
    // Modulators run from a message-thread timer the window starts (60 FPS).
    ModulatorEngine::getInstance().startTimer(16);

    // Engine -> timeline: position, play and record state, session clip state events and
    // the trigger state of transport-synced devices all ride on this timer.
    positionTimer_ = std::make_unique<PlaybackPositionTimer>(engine_, *timeline_);
    positionTimer_->onPlayStateChanged = [this](bool playing) {
        if (linkSession_)
            linkSession_->transportChanged(playing);
    };
    positionTimer_->start();

    // Both sync sources ask rather than tell, so switching from one to the other leaves the
    // engine with whichever is on, in either order of the two hearing it (#3190).
    linkSession_ = std::make_unique<AbletonLinkSession>(AbletonLinkSession::Hooks{
        .setProjectTempo = [this](double bpm) { timeline_->dispatch(SetTempoEvent{bpm}); },
        .followTempoLane = [this](bool) { applySyncSource(); },
        .setPhaseSource = [this](PhaseSource*) { applySyncSource(); },
        .setTransportPlaying =
            [this](bool playing) {
                if (playing)
                    timeline_->dispatch(StartPlaybackEvent{});
                else
                    timeline_->dispatch(StopPlaybackEvent{});
            },
    });
    clockFollower_ = std::make_unique<MidiClockFollower>(MidiClockFollower::Hooks{
        .setProjectTempo = [this](double bpm) { timeline_->dispatch(SetTempoEvent{bpm}); },
        .playFrom =
            [this](double beat) {
                timeline_->dispatch(StopPlaybackEvent{});
                timeline_->dispatch(SetEditPositionBeatsEvent{beat});
                timeline_->dispatch(StartPlaybackEvent{});
            },
        .stopPlaying = [this] { timeline_->dispatch(StopPlaybackEvent{}); },
        .locate = [this](double beat) { timeline_->dispatch(SetEditPositionBeatsEvent{beat}); },
    });
    clockFollower_->onStateChanged = [this] { applySyncSource(); };
    applySyncSource();

    // As the window does, so "the selection" means something to the agents from the start.
    SelectionManager::getInstance().selectTrack(MASTER_TRACK_ID);
}

void CoreSession::applySyncSource() {
    PhaseSource* source = nullptr;
    if (linkSession_ && linkSession_->isEnabled())
        source = linkSession_.get();
    else if (clockFollower_ && clockFollower_->isEnabled())
        source = clockFollower_.get();
    engine_.setTempoLaneFollowed(source == nullptr);
    engine_.setPhaseSource(source);
}

}  // namespace magda
