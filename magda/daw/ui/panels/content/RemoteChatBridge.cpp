// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "RemoteChatBridge.hpp"

#include "../../../../agents/ai_settings.hpp"
#include "../../../api/magda_api_live.hpp"
#include "AIChatConsoleContent.hpp"
#include "core/Config.hpp"

namespace magda::daw::ui {

RemoteChatBridge::RemoteChatBridge(MagdaApiLive& api) : api_(api) {
    api_.setChatHooks({
        .chat = [this] { return console().remoteView(); },
        .commands = [this] { return console().remoteCommands(); },
        .send =
            [this](const std::string& text) {
                return console().remoteSend(juce::String::fromUTF8(text.c_str()));
            },
        .cancel = [this] { console().remoteCancel(); },
        .clear = [this] { console().remoteClear(); },
        .aiSettings = [] { return magda::readAiSettings(Config::getInstance()); },
        .updateAiSettings =
            [](const magda::AiSettingsPatch& patch) {
                auto& config = Config::getInstance();
                auto problem = magda::applyAiSettings(config, patch);
                if (problem.empty())
                    config.save();
                return problem;
            },
        .setEmbeddedModelLoaded =
            [](bool loaded) {
                return magda::setEmbeddedModelLoaded(Config::getInstance(), loaded);
            },
    });
}

RemoteChatBridge::~RemoteChatBridge() {
    api_.setChatHooks({});
    offScreen_.reset();
}

AIChatConsoleContent& RemoteChatBridge::console() {
    // The panel's console when there is one; `current()` finds ours too once it exists.
    if (auto* existing = AIChatConsoleContent::current())
        return *existing;
    offScreen_ = std::make_unique<AIChatConsoleContent>();
    offScreen_->setSize(480, 640);
    return *offScreen_;
}

}  // namespace magda::daw::ui
