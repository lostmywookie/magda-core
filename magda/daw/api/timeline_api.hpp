// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>
#include <optional>
#include <vector>

namespace magda {

/** The click and the bars counted in before a recording. */
struct MetronomeState {
    bool enabled = false;
    /// The engine's own numbering: 0 none, 1 one bar, 2 two bars, 3 two beats, 4 one beat.
    int countInMode = 0;

    bool operator==(const MetronomeState&) const = default;
};

/** Where a recording starts and ends by itself. */
struct PunchState {
    /// False until a region has been set; the beats mean nothing then.
    bool hasRegion = false;
    double startBeats = 0.0;
    double endBeats = 0.0;
    bool inEnabled = false;
    bool outEnabled = false;

    bool operator==(const PunchState&) const = default;
};

/** What an edit of a whole stretch of time does to what lies in and after it. */
enum class TimeRipple { Insert, Delete, Duplicate };

/** A named place on the timeline. */
struct TimelineMarkerInfo {
    int id = 0;
    double positionBeats = 0.0;
    juce::String name;
    std::uint32_t colourArgb = 0xFF9E9E9E;

    bool operator==(const TimelineMarkerInfo&) const = default;
};

/**
 * What the transport bar and the ruler decide besides play, stop and loop: the
 * metronome, the count-in, the punch region and the named markers.
 *
 * The first three are the state of the running application and are not saved; markers
 * are part of the project. None of it is in the undo history, as in the window.
 */
class TimelineApi {
  public:
    virtual ~TimelineApi() = default;

    /** False when no timeline is attached; the writes do nothing then. */
    virtual bool available() const = 0;

    virtual MetronomeState metronome() const = 0;
    virtual void setMetronome(const MetronomeState& state) = 0;

    virtual PunchState punch() const = 0;
    /** Sets the region; a first region switches punch in and out on, as dragging one does. */
    virtual void setPunchRegion(double startBeats, double endBeats) = 0;
    /** Needs a region: without one the timeline keeps both off. */
    virtual void setPunchEnabled(bool inEnabled, bool outEnabled) = 0;
    virtual void clearPunch() = 0;

    virtual std::vector<TimelineMarkerInfo> markers() const = 0;
    /**
     * The new marker's id, or the id of the marker already at that position: the
     * timeline never stacks two. 0 when no timeline is attached.
     */
    virtual int addMarker(double positionBeats, const juce::String& name,
                          std::optional<std::uint32_t> colourArgb) = 0;
    /** False when there is no such marker. The position is kept within the timeline. */
    virtual bool updateMarker(const TimelineMarkerInfo& marker) = 0;
    virtual bool removeMarker(int markerId) = 0;

    /**
     * Move, drop or copy the markers of a beat range as an all-track edit of time does.
     * It runs as an undoable command, so it lands in the undo step of the request that
     * asks for it. Nothing when no timeline is attached.
     */
    virtual void rippleMarkers(TimeRipple /*ripple*/, double /*startBeat*/, double /*endBeat*/) {}

    /** Make the timeline as long as the project setting says, as the settings dialog does. */
    virtual void applyTimelineLength(int /*bars*/) {}
};

}  // namespace magda
