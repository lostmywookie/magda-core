// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>

#include "../project/ProjectInfo.hpp"
#include "timeline_api.hpp"

namespace magda {

class AudioEngine;
class MagdaApiLive;
class TimelineController;

/**
 * What a window does after the API changed something it shows. All optional: a process
 * with no window leaves them empty.
 */
struct TimelineAttachment {
    /// The metronome or the count-in was set; the engine already has it.
    std::function<void(const MetronomeState&)> metronomeChanged;
    /// A project was opened, made or closed and the timeline holds its tempo, loop and markers.
    std::function<void(const ProjectInfo&)> projectRestored;
};

/**
 * @brief Wire the live API's transport, project and timeline hooks to a timeline
 *        controller and its engine.
 *
 * Play, stop, seek, record and the loop go through the controller as the transport bar's
 * buttons do; the metronome, the punch region and the markers the way the bar and the
 * ruler send them. The main window calls it with its own controller, a windowless launch
 * with the one its core session owns, so both answer the same operations the same way.
 *
 * @p timeline and @p engine must outlive the attachment: call detachTimelineFromApi()
 * before either goes.
 */
void attachTimelineToApi(MagdaApiLive& api, TimelineController& timeline, AudioEngine& engine,
                         TimelineAttachment attachment = {});

/** @brief Take the hooks away again: the transport writes do nothing, the timeline is unavailable.
 */
void detachTimelineFromApi(MagdaApiLive& api);

}  // namespace magda
