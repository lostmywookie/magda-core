// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <utility>

#include "timeline_api.hpp"

namespace magda {

/**
 * Forwards to whoever owns the timeline: the application wires the hooks to its
 * TimelineController, engine and transport bar, so a change made here is the change the
 * buttons make. Without hooks nothing is available.
 */
class TimelineApiLive : public TimelineApi {
  public:
    struct Hooks {
        std::function<MetronomeState()> metronome;
        std::function<void(const MetronomeState&)> setMetronome;
        std::function<PunchState()> punch;
        std::function<void(double, double)> setPunchRegion;
        std::function<void(bool, bool)> setPunchEnabled;
        std::function<void()> clearPunch;
        std::function<std::vector<TimelineMarkerInfo>()> markers;
        std::function<int(double, const juce::String&, std::optional<std::uint32_t>)> addMarker;
        std::function<bool(const TimelineMarkerInfo&)> updateMarker;
        std::function<bool(int)> removeMarker;
        /// Optional: the facade answers without them.
        std::function<void(TimeRipple, double, double)> rippleMarkers;
        std::function<void(int)> applyTimelineLength;

        bool complete() const {
            return metronome && setMetronome && punch && setPunchRegion && setPunchEnabled &&
                   clearPunch && markers && addMarker && updateMarker && removeMarker;
        }
    };

    void setHooks(Hooks hooks) {
        hooks_ = std::move(hooks);
    }

    bool available() const override {
        return hooks_.complete();
    }

    MetronomeState metronome() const override {
        return available() ? hooks_.metronome() : MetronomeState{};
    }
    void setMetronome(const MetronomeState& state) override {
        if (available())
            hooks_.setMetronome(state);
    }

    PunchState punch() const override {
        return available() ? hooks_.punch() : PunchState{};
    }
    void setPunchRegion(double startBeats, double endBeats) override {
        if (available())
            hooks_.setPunchRegion(startBeats, endBeats);
    }
    void setPunchEnabled(bool inEnabled, bool outEnabled) override {
        if (available())
            hooks_.setPunchEnabled(inEnabled, outEnabled);
    }
    void clearPunch() override {
        if (available())
            hooks_.clearPunch();
    }

    std::vector<TimelineMarkerInfo> markers() const override {
        return available() ? hooks_.markers() : std::vector<TimelineMarkerInfo>{};
    }
    int addMarker(double positionBeats, const juce::String& name,
                  std::optional<std::uint32_t> colourArgb) override {
        return available() ? hooks_.addMarker(positionBeats, name, colourArgb) : 0;
    }
    bool updateMarker(const TimelineMarkerInfo& marker) override {
        return available() && hooks_.updateMarker(marker);
    }
    bool removeMarker(int markerId) override {
        return available() && hooks_.removeMarker(markerId);
    }
    void rippleMarkers(TimeRipple ripple, double startBeat, double endBeat) override {
        if (hooks_.rippleMarkers)
            hooks_.rippleMarkers(ripple, startBeat, endBeat);
    }
    void applyTimelineLength(int bars) override {
        if (hooks_.applyTimelineLength)
            hooks_.applyTimelineLength(bars);
    }

  private:
    Hooks hooks_;
};

}  // namespace magda
