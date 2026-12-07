// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <utility>

#include "chat_api.hpp"

namespace magda {

/**
 * Forwards to the application's AI console. The console is a panel of the window, so the
 * application wires the hooks (and makes a console when the panel was never opened);
 * without hooks nothing is available.
 */
class ChatApiLive : public ChatApi {
  public:
    struct Hooks {
        std::function<ChatView()> chat;
        std::function<std::vector<ChatCommand>()> commands;
        std::function<std::string(const std::string&)> send;
        std::function<void()> cancel;
        std::function<void()> clear;
        /// The settings live with the agents, which this library does not link; optional.
        std::function<AiSettings()> aiSettings;
        std::function<std::string(const AiSettingsPatch&)> updateAiSettings;
        std::function<std::string(bool)> setEmbeddedModelLoaded;
        std::function<std::string(const std::string&, const std::optional<std::string>&)>
            testAiProvider;
        std::function<std::string(const std::optional<std::string>&,
                                  const std::optional<std::string>&)>
            probeLocalServer;

        bool complete() const {
            return chat && commands && send && cancel && clear;
        }
    };

    void setHooks(Hooks hooks) {
        hooks_ = std::move(hooks);
    }

    ChatView chat() override {
        return hooks_.complete() ? hooks_.chat() : ChatView{};
    }
    std::vector<ChatCommand> commands() override {
        return hooks_.complete() ? hooks_.commands() : std::vector<ChatCommand>{};
    }
    std::string send(const std::string& text) override {
        return hooks_.complete() ? hooks_.send(text) : std::string("the AI console is not running");
    }
    void cancel() override {
        if (hooks_.complete())
            hooks_.cancel();
    }
    void clear() override {
        if (hooks_.complete())
            hooks_.clear();
    }

    std::optional<AiSettings> aiSettings() override {
        if (!hooks_.aiSettings)
            return std::nullopt;
        return hooks_.aiSettings();
    }
    std::string updateAiSettings(const AiSettingsPatch& patch) override {
        return hooks_.updateAiSettings ? hooks_.updateAiSettings(patch)
                                       : std::string("the AI settings are not available");
    }
    std::string setEmbeddedModelLoaded(bool loaded) override {
        return hooks_.setEmbeddedModelLoaded ? hooks_.setEmbeddedModelLoaded(loaded)
                                             : std::string("the AI settings are not available");
    }
    std::string testAiProvider(const std::string& provider,
                               const std::optional<std::string>& key) override {
        return hooks_.testAiProvider ? hooks_.testAiProvider(provider, key)
                                     : std::string("the AI settings are not available");
    }
    std::string probeLocalServer(const std::optional<std::string>& url,
                                 const std::optional<std::string>& key) override {
        return hooks_.probeLocalServer ? hooks_.probeLocalServer(url, key)
                                       : std::string("the AI settings are not available");
    }

  private:
    Hooks hooks_;
};

}  // namespace magda
