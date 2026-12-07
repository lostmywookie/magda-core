// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <optional>

#include "magda_api.hpp"
#include "remote_handler_fields.hpp"
#include "remote_handlers.hpp"
#include "timeline_api.hpp"

/**
 * @file
 * @brief The metronome, the count-in, the punch region and the timeline markers.
 *
 * What the transport bar and the ruler hold besides play, stop and loop, for a front end
 * that is not that window. None of it is in the undo history there, so these are control
 * operations: no undo step and no revision. Markers are saved with the project and mark
 * it unsaved; the rest is the state of the running application.
 */

namespace magda::remote::handlers {

namespace {

/// The engine numbers its count-in modes; the wire names them.
constexpr std::array<const char*, 5> kCountInNames = {"none", "1_bar", "2_bars", "2_beats",
                                                      "1_beat"};

juce::String countInName(int mode) {
    const auto index = static_cast<size_t>(std::clamp(mode, 0, 4));
    return kCountInNames[index];
}

int countInMode(const juce::String& name) {
    for (size_t index = 0; index < kCountInNames.size(); ++index)
        if (name == kCountInNames[index])
            return static_cast<int>(index);
    return 0;
}

HandlerResult noTimeline() {
    return HandlerResult::fail(ErrorCode::Conflict, "no timeline is attached");
}

juce::var metronomeJson(const MetronomeState& state) {
    auto* object = new juce::DynamicObject();
    object->setProperty("enabled", state.enabled);
    object->setProperty("countIn", countInName(state.countInMode));
    return object;
}

juce::var punchJson(const PunchState& state) {
    auto* object = new juce::DynamicObject();
    if (state.hasRegion) {
        auto* region = new juce::DynamicObject();
        region->setProperty("startBeats", state.startBeats);
        region->setProperty("endBeats", state.endBeats);
        object->setProperty("region", region);
    } else {
        object->setProperty("region", juce::var());
    }
    object->setProperty("inEnabled", state.hasRegion && state.inEnabled);
    object->setProperty("outEnabled", state.hasRegion && state.outEnabled);
    return object;
}

juce::var markerJson(const TimelineMarkerInfo& marker) {
    auto* object = new juce::DynamicObject();
    object->setProperty("id", marker.id);
    object->setProperty("positionBeats", marker.positionBeats);
    object->setProperty("name", marker.name);
    object->setProperty("colourArgb", static_cast<juce::int64>(marker.colourArgb));
    return object;
}

juce::var markersJson(const std::vector<TimelineMarkerInfo>& markers) {
    juce::Array<juce::var> array;
    for (const auto& marker : markers)
        array.add(markerJson(marker));
    return array;
}

std::optional<TimelineMarkerInfo> findMarker(const std::vector<TimelineMarkerInfo>& markers,
                                             int id) {
    const auto found = std::ranges::find(markers, id, &TimelineMarkerInfo::id);
    return found == markers.end() ? std::nullopt : std::optional(*found);
}

std::uint32_t readColour(const juce::var& input) {
    return static_cast<std::uint32_t>(static_cast<juce::int64>(input["colourArgb"]));
}

}  // namespace

HandlerResult metronomeGet(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(metronomeJson(api.timeline().metronome()));
}

HandlerResult metronomeSet(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& timeline = api.timeline();
    if (!timeline.available())
        return noTimeline();
    if (!has(input, "enabled") && !has(input, "countIn"))
        return HandlerResult::fail(ErrorCode::ValidationFailed, "nothing to set");

    const auto before = timeline.metronome();
    auto state = before;
    state.enabled = readBool(input, "enabled", state.enabled);
    if (has(input, "countIn"))
        state.countInMode = countInMode(input["countIn"].toString());
    if (state == before)
        return HandlerResult::unchanged(metronomeJson(before));

    timeline.setMetronome(state);
    return HandlerResult::ok(metronomeJson(timeline.metronome()));
}

HandlerResult punchGet(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(punchJson(api.timeline().punch()));
}

HandlerResult punchSet(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& timeline = api.timeline();
    if (!timeline.available())
        return noTimeline();

    const bool hasStart = has(input, "startBeats"), hasEnd = has(input, "endBeats");
    const bool hasIn = has(input, "inEnabled"), hasOut = has(input, "outEnabled");
    if (!hasStart && !hasEnd && !hasIn && !hasOut)
        return HandlerResult::fail(ErrorCode::ValidationFailed, "nothing to set");
    if (hasStart != hasEnd)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "startBeats and endBeats come together");

    const auto before = timeline.punch();
    if (hasStart) {
        const auto start = readDouble(input, "startBeats"), end = readDouble(input, "endBeats");
        if (!(end > start))
            return HandlerResult::fail(ErrorCode::ValidationFailed,
                                       "endBeats must be after startBeats");
        timeline.setPunchRegion(start, end);
    } else if (!before.hasRegion) {
        return HandlerResult::fail(ErrorCode::Conflict, "punch in and out need a region first");
    }

    if (hasIn || hasOut) {
        // A first region comes with both on; what the caller asked for is applied on top.
        const auto now = timeline.punch();
        timeline.setPunchEnabled(readBool(input, "inEnabled", now.inEnabled),
                                 readBool(input, "outEnabled", now.outEnabled));
    }

    const auto after = timeline.punch();
    return after == before ? HandlerResult::unchanged(punchJson(after))
                           : HandlerResult::ok(punchJson(after));
}

HandlerResult punchClear(MagdaApi& api, const juce::var&, const RequestContext&) {
    auto& timeline = api.timeline();
    if (!timeline.available())
        return noTimeline();
    if (!timeline.punch().hasRegion)
        return HandlerResult::unchanged(punchJson(timeline.punch()));
    timeline.clearPunch();
    return HandlerResult::ok(punchJson(timeline.punch()));
}

HandlerResult markersList(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(markersJson(api.timeline().markers()));
}

HandlerResult markersCreate(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& timeline = api.timeline();
    if (!timeline.available())
        return noTimeline();

    const auto colour =
        has(input, "colourArgb") ? std::optional(readColour(input)) : std::nullopt;
    const auto id = timeline.addMarker(static_cast<double>(input["positionBeats"]),
                                       input["name"].toString().trim(), colour);
    const auto marker = findMarker(timeline.markers(), id);
    if (!marker)
        return HandlerResult::fail(ErrorCode::InternalError, "the marker was not created");
    return HandlerResult::ok(markerJson(*marker));
}

HandlerResult markersUpdate(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& timeline = api.timeline();
    if (!timeline.available())
        return noTimeline();
    if (!has(input, "positionBeats") && !has(input, "name") && !has(input, "colourArgb"))
        return HandlerResult::fail(ErrorCode::ValidationFailed, "nothing to update");

    const auto id = static_cast<int>(input["markerId"]);
    const auto before = findMarker(timeline.markers(), id);
    if (!before)
        return notFound("marker", id);

    auto marker = *before;
    marker.positionBeats = readDouble(input, "positionBeats", marker.positionBeats);
    if (has(input, "name")) {
        const auto name = input["name"].toString().trim();
        if (name.isEmpty())
            return HandlerResult::fail(ErrorCode::ValidationFailed, "a marker has a name");
        marker.name = name;
    }
    if (has(input, "colourArgb"))
        marker.colourArgb = readColour(input);
    if (marker == *before)
        return HandlerResult::unchanged(markerJson(*before));

    if (!timeline.updateMarker(marker))
        return notFound("marker", id);
    const auto after = findMarker(timeline.markers(), id);
    return HandlerResult::ok(markerJson(after.value_or(marker)));
}

HandlerResult markersRemove(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& timeline = api.timeline();
    if (!timeline.available())
        return noTimeline();
    const auto id = static_cast<int>(input["markerId"]);
    if (!timeline.removeMarker(id))
        return notFound("marker", id);
    return HandlerResult::ok(markersJson(timeline.markers()));
}

}  // namespace magda::remote::handlers
