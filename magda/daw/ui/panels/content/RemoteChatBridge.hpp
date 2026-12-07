// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>

namespace magda {
class MagdaApiLive;
}

namespace magda::daw::ui {

class AIChatConsoleContent;

/**
 * @brief The AI console and the AI settings, for a front end that is not MAGDA's window.
 *
 * Fills the API's chat hooks, and lists the models that the libraries above the engine
 * download: the assistant's, the command model and the speech model. The conversation is
 * the panel's own console when a window
 * has built one, so both show the same messages; otherwise a console kept off screen,
 * a component with no peer that is never painted. That is the whole of it in a
 * `--windowless` launch, where there is no panel to find.
 *
 * App level, not in the engine library: the console and the AI settings belong to the
 * agents library, which the engine library must not include. Build it after
 * `TrackManager::setAudioEngine`, or the console makes a facade of its own instead of
 * using the engine's. Message thread.
 */
class RemoteChatBridge {
  public:
    explicit RemoteChatBridge(MagdaApiLive& api);
    ~RemoteChatBridge();

    RemoteChatBridge(const RemoteChatBridge&) = delete;
    RemoteChatBridge& operator=(const RemoteChatBridge&) = delete;

  private:
    AIChatConsoleContent& console();

    MagdaApiLive& api_;
    std::unique_ptr<AIChatConsoleContent> offScreen_;
};

}  // namespace magda::daw::ui
