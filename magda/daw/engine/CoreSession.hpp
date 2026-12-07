// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>

namespace magda {

class AbletonLinkSession;
class AudioEngine;
class MagdaApiLive;
class MidiClockFollower;
class PlaybackPositionTimer;
class TimelineController;

/**
 * @brief What the main window owns that is not a window, for a launch that has none.
 *
 * `MAGDA --windowless` is the engine of another front end and never builds MainWindow.
 * The window is more than components, though: the timeline controller every transport
 * command goes through lives in its main view, the timer that carries the engine's
 * position and play state back to that controller in its main component, and the same
 * constructors load the controllers, start the modulators and wire the remote API's
 * transport, project and timeline hooks. This is that part and nothing else: no
 * component, no peer, no menu.
 *
 * Message thread. Destroy it before the engine it was given.
 */
class CoreSession {
  public:
    CoreSession(AudioEngine& engine, MagdaApiLive& api);
    ~CoreSession();

    CoreSession(const CoreSession&) = delete;
    CoreSession& operator=(const CoreSession&) = delete;

    /** @brief Start the timers and the sync sources. Needs a running message loop. */
    void start();

    TimelineController& timeline() {
        return *timeline_;
    }

  private:
    /// Hand the engine whichever sync source is on, Ableton Link or a MIDI clock (#3190).
    void applySyncSource();

    AudioEngine& engine_;
    MagdaApiLive& api_;
    std::unique_ptr<TimelineController> timeline_;
    std::unique_ptr<PlaybackPositionTimer> positionTimer_;
    std::unique_ptr<AbletonLinkSession> linkSession_;
    std::unique_ptr<MidiClockFollower> clockFollower_;
};

}  // namespace magda
