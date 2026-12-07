// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/**
 * @file
 * @brief The AI console as a front end without MAGDA's window sees it.
 *
 * The conversation, its agents and its slash commands live in the console panel. This is
 * the narrow view of it the Remote API needs: read the log, send a line, stop the answer,
 * clear. A message sent here is the message typed into the console, so it goes to the
 * same agents with the same memory, and a console on screen shows it.
 */

namespace magda {

/** One block of the log: a message of the user's, or something MAGDA said. */
struct ChatBlock {
    bool user = false;
    std::string text;
    /// Drawn dimmed: a note beside the conversation, or the "Thinking" placeholder.
    bool dim = false;
    bool error = false;
    /// For a user's message: what it was about ("Bass"); empty for the whole project.
    std::string target;
};

struct ChatView {
    /// False when no console can be reached; everything else is then empty.
    bool available = false;
    /// A request is running: `send` is refused and `cancel` stops it.
    bool busy = false;
    /// What the running request is doing ("Running clips.get"), empty when unknown or idle.
    std::string activity;
    std::vector<ChatBlock> blocks;
    /// Counts every change of the log and the activity, so a poll can tell nothing moved.
    std::int64_t revision = 0;
    /// What the next message will be about: the selected track or clip, as the console words it.
    std::string target;
    /// The user agent that keeps the chat until another command; empty for none.
    std::string agent;
    /// One line on the model in use, as the console's footer shows it.
    std::string status;
};

/** A slash command of the console, for a front end's completion list. */
struct ChatCommand {
    std::string name;  // without the slash
    std::string description;
    std::string usage;
};

/** How a question put to a provider or to the local server went. */
struct AiProbe {
    /// "idle" before the first one, then "running", "ok" or "failed".
    std::string state = "idle";
    /// What came back: how long the answer took, or what went wrong.
    std::string message;
};

/** A cloud provider the agents can call with an API key. */
struct AiProvider {
    std::string id;  // "openai_chat", "anthropic", ...
    std::string name;
    /// Whether a key is stored. The key itself is never read back.
    bool hasKey = false;
    /// Model ids worth offering; the field stays free text.
    std::vector<std::string> models;
    /// The last test of its key.
    AiProbe test;
};

struct AiPreset {
    std::string id;
    std::string name;
    /// Its cloud agents come from a cloud preset, which a change names (cloudPreset).
    bool hybrid = false;
};

/** Which provider and model one kind of work goes to. */
struct AiAgent {
    std::string role;  // "command", "music", ...
    std::string provider;
    std::string model;  // empty for the local providers
};

struct AiSettings {
    /// The preset in use; "advanced" when the agents were set one by one.
    std::string preset;
    std::vector<AiPreset> presets;
    std::vector<AiProvider> providers;
    /// Provider ids an agent may be given, the local ones included.
    std::vector<std::string> agentProviders;
    std::vector<AiAgent> agents;

    std::string localServerUrl;
    std::string localServerModel;
    bool localServerHasKey = false;

    /// The GGUF file the embedded provider runs, and whether it is in memory.
    std::string embeddedModelPath;
    bool embeddedModelLoaded = false;
    bool embeddedModelLoading = false;
    /// Why the last load failed; empty after a load that worked.
    std::string embeddedModelError;

    bool toolLoop = false;

    /// The cloud preset whose provider the music agent is on; empty when it is on none.
    std::string cloudPreset;
    /// The last question to the local server, and the models it said it has.
    AiProbe localServerProbe;
    std::vector<std::string> localServerModels;
};

/** A change of the AI settings; what is left out keeps its value. */
struct AiSettingsPatch {
    std::optional<std::string> preset;
    /// Setting agents one by one makes the preset "advanced".
    std::vector<AiAgent> agents;
    /// Provider id and key; an empty key forgets the stored one.
    std::vector<std::pair<std::string, std::string>> keys;
    std::optional<std::string> localServerUrl;
    std::optional<std::string> localServerModel;
    std::optional<std::string> localServerKey;
    std::optional<std::string> embeddedModelPath;
    std::optional<bool> toolLoop;
    /// With a Hybrid preset: the cloud preset its cloud agents are taken from.
    std::optional<std::string> cloudPreset;
};

class ChatApi {
  public:
    virtual ~ChatApi() = default;

    /** The AI settings; nothing where this MAGDA cannot reach them. */
    virtual std::optional<AiSettings> aiSettings() = 0;
    /** @return empty on success, else what is wrong with the change (nothing was changed). */
    virtual std::string updateAiSettings(const AiSettingsPatch& patch) = 0;
    /** Load the embedded model into memory, or let it go. @return empty, or why not. */
    virtual std::string setEmbeddedModelLoaded(bool loaded) = 0;
    /**
     * Put one short question to a cloud provider, with @p key or else the stored one. It
     * runs on a thread of its own; the settings say how it went.
     * @return empty when it was started, else why not.
     */
    virtual std::string testAiProvider(const std::string& /*provider*/,
                                       const std::optional<std::string>& /*key*/) {
        return "the AI settings are not available";
    }
    /**
     * Ask the local server which models it has, at @p url with @p key or else the stored
     * ones. It runs on a thread of its own; the settings say how it went.
     * @return empty when it was started, else why not.
     */
    virtual std::string probeLocalServer(const std::optional<std::string>& /*url*/,
                                         const std::optional<std::string>& /*key*/) {
        return "the AI settings are not available";
    }

    virtual ChatView chat() = 0;
    virtual std::vector<ChatCommand> commands() = 0;

    /** Send a line as if typed into the console. @return empty on success, else why not. */
    virtual std::string send(const std::string& text) = 0;
    /** Stop the running request; nothing happens when none runs. */
    virtual void cancel() = 0;
    /** Empty the log and the agents' memory of the conversation. */
    virtual void clear() = 0;
};

}  // namespace magda
