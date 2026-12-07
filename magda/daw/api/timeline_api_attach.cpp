// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "timeline_api_attach.hpp"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "../core/UndoManager.hpp"
#include "../engine/AudioEngine.hpp"
#include "../ui/state/MarkerRippleCommand.hpp"
#include "../ui/state/TimelineController.hpp"
#include "../ui/state/TimelineEvents.hpp"
#include "magda_api_live.hpp"

namespace magda {

void attachTimelineToApi(MagdaApiLive& api, TimelineController& timeline, AudioEngine& engine,
                         TimelineAttachment attachment) {
    auto* tc = &timeline;
    auto* eng = &engine;

    // Through the same TimelineController dispatch the on-screen buttons use, so a remote
    // or scripted play() honours the edit position rather than the engine's stop position.
    api.setTransportPlayDispatcher([tc] { tc->dispatch(StartPlaybackEvent{}); });
    api.setTransportStopDispatcher([tc] { tc->dispatch(StopPlaybackEvent{}); });
    // Straight to the controller event: a scripted toggle never promotes a time selection
    // to the loop, as the window's own button may.
    api.setTransportLoopDispatcher(
        [tc](bool enabled) { tc->dispatch(SetLoopEnabledEvent{enabled}); });
    // While playing, the edit position is only the return point, so the engine moves too.
    api.setTransportSeekDispatcher([tc, eng](double beats) {
        tc->dispatch(SetEditPositionBeatsEvent{beats});
        if (eng->isPlaying())
            eng->locate(tc->getState().beatsToSeconds(beats));
    });
    api.setTransportRecordDispatcher([tc, eng](bool recording) {
        if (recording != eng->isRecording())
            tc->dispatch(StartRecordEvent{});
    });
    // As the menu's Open and New do: a project opened over the API otherwise kept the
    // previous project's tempo, loop and markers in the timeline, and the engine's loop flag.
    api.setProjectRestorer([tc, restored = attachment.projectRestored](const ProjectInfo& info) {
        tc->restoreProjectState(info.tempo, info.timeSignatureNumerator,
                                info.timeSignatureDenominator, info.loopEnabled,
                                info.loopStartBeats, info.loopEndBeats, info.markers,
                                info.timelineLengthBars);
        if (restored)
            restored(info);
    });
    // A range set behind the controller's back is lost on the next loop toggle.
    api.setProjectLoopRangeDispatcher([tc](double startBeats, double endBeats) {
        tc->dispatch(SetLoopRegionBeatsEvent{startBeats, endBeats, false});
    });

    api.setTimelineHooks({
        .metronome =
            [eng] { return MetronomeState{eng->isMetronomeEnabled(), eng->getCountInMode()}; },
        .setMetronome =
            [eng, changed = attachment.metronomeChanged](const MetronomeState& state) {
                eng->setMetronomeEnabled(state.enabled);
                eng->setCountInMode(state.countInMode);
                if (changed)
                    changed(state);
            },
        .punch =
            [tc] {
                const auto& punch = tc->getState().punch;
                PunchState state;
                state.hasRegion = punch.isValid();
                if (state.hasRegion) {
                    state.startBeats = punch.startBeats;
                    state.endBeats = punch.endBeats;
                    state.inEnabled = punch.punchInEnabled;
                    state.outEnabled = punch.punchOutEnabled;
                }
                return state;
            },
        .setPunchRegion =
            [tc](double startBeats, double endBeats) {
                tc->dispatch(SetPunchRegionBeatsEvent{startBeats, endBeats});
            },
        .setPunchEnabled =
            [tc](bool inEnabled, bool outEnabled) {
                tc->dispatch(SetPunchInEnabledEvent{inEnabled});
                tc->dispatch(SetPunchOutEnabledEvent{outEnabled});
            },
        .clearPunch = [tc] { tc->dispatch(ClearPunchRegionEvent{}); },
        .markers =
            [tc] {
                std::vector<TimelineMarkerInfo> markers;
                for (const auto& marker : tc->getState().markers)
                    markers.push_back({marker.id, marker.positionBeats, marker.name,
                                       static_cast<std::uint32_t>(marker.colour.getARGB())});
                return markers;
            },
        .addMarker =
            [tc](double positionBeats, const juce::String& name,
                 std::optional<std::uint32_t> colourArgb) {
                AddMarkerBeatsEvent event{positionBeats, name};
                if (colourArgb)
                    event.colour = juce::Colour(*colourArgb);
                tc->dispatch(event);
                // The new marker, or the one that was already at that place, is selected.
                return tc->getState().selectedMarkerId;
            },
        .updateMarker =
            [tc](const TimelineMarkerInfo& marker) {
                if (!std::ranges::contains(tc->getState().markers, marker.id, &TimelineMarker::id))
                    return false;
                tc->dispatch(UpdateMarkerEvent{marker.id, marker.positionBeats, marker.name,
                                               juce::Colour(marker.colourArgb)});
                return true;
            },
        .removeMarker =
            [tc](int markerId) {
                if (!std::ranges::contains(tc->getState().markers, markerId, &TimelineMarker::id))
                    return false;
                tc->dispatch(RemoveMarkerEvent{markerId});
                return true;
            },
        // An edit of time on every track takes the markers with it, as the Edit menu's own
        // commands do; the command joins the caller's undo step.
        .rippleMarkers =
            [](TimeRipple ripple, double startBeat, double endBeat) {
                const auto mode = ripple == TimeRipple::Insert ? RippleMarkersCommand::Mode::Insert
                                  : ripple == TimeRipple::Delete
                                      ? RippleMarkersCommand::Mode::Delete
                                      : RippleMarkersCommand::Mode::Duplicate;
                UndoManager::getInstance().executeCommand(
                    std::make_unique<RippleMarkersCommand>(mode, startBeat, endBeat));
            },
        .applyTimelineLength =
            [tc](int bars) {
                tc->dispatch(SetTimelineLengthBeatsEvent{static_cast<double>(bars) *
                                                         tc->getState().tempo.beatsPerBar()});
            },
    });
}

void detachTimelineFromApi(MagdaApiLive& api) {
    api.setTransportPlayDispatcher({});
    api.setTransportStopDispatcher({});
    api.setTransportLoopDispatcher({});
    api.setTransportSeekDispatcher({});
    api.setTransportRecordDispatcher({});
    api.setProjectRestorer({});
    api.setProjectLoopRangeDispatcher({});
    api.setTimelineHooks({});
}

}  // namespace magda
