// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "../daw/api/chat_api.hpp"
#include "../daw/core/Config.hpp"

/**
 * @file
 * @brief The AI settings as the Remote API reads and writes them.
 *
 * What Settings > AI does with its pages, as three functions over Config: read, change,
 * and load the embedded model. They live with the presets rather than with the API, which
 * is linked below this library. A key is written and never read back.
 */

namespace magda {

AiSettings readAiSettings(const Config& config);

/**
 * Checks the whole change before making any of it, so a refused change changes nothing.
 * Leaves saving to the caller. @return empty on success, else what is wrong.
 */
std::string applyAiSettings(Config& config, const AiSettingsPatch& patch);

/**
 * Loads the embedded model's file on a thread of its own, or lets the model go.
 * @return empty when the load was started (or the model let go), else why not.
 */
std::string setEmbeddedModelLoaded(const Config& config, bool loaded);

/**
 * One short request to a cloud provider, with @p key or else the stored one, on a thread
 * of its own. readAiSettings says how it went, under the provider.
 * @return empty when it was started, else why not.
 */
std::string testAiProvider(const Config& config, const std::string& provider,
                           const std::optional<std::string>& key);

/**
 * Asks an OpenAI-compatible server which models it has (GET <url>/models), at @p url with
 * @p key or else the stored ones, on a thread of its own. readAiSettings says how it went
 * and what the server listed.
 * @return empty when it was started, else why not.
 */
std::string probeLocalServer(const Config& config, const std::optional<std::string>& url,
                             const std::optional<std::string>& key);

/** What a local server said it has. */
struct LocalServerModels {
    bool ok = false;
    std::vector<std::string> models;
    std::string error;
};

/**
 * The two requests themselves, which block. A test puts its own in their place and never
 * reaches the network; an empty function puts the real one back.
 */
using AiProviderRequest = std::function<AiProbe(const Config::AgentLLMConfig&)>;
using LocalServerRequest =
    std::function<LocalServerModels(const std::string& url, const std::string& key)>;
void setAiProviderRequest(AiProviderRequest request);
void setLocalServerRequest(LocalServerRequest request);

/** Wait until no such request runs. @return false when @p timeoutMs passed first. */
bool waitForAiProbes(int timeoutMs);

}  // namespace magda
