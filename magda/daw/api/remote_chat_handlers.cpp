// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include "chat_api.hpp"
#include "magda_api.hpp"
#include "remote_handler_fields.hpp"
#include "remote_handlers.hpp"

/**
 * @file
 * @brief The AI console: read the conversation, send a line, stop the answer, clear.
 *
 * A message sent here is the message typed into the console panel: the same agents answer
 * it with the same memory, and what they change in the project they change through the
 * operations of this API, each its own undo step. So sending is no undo step itself, and
 * there is no event for the log: a client reads `chat.get` again while `busy` is set,
 * passing the revision it has so that an unchanged log is not sent twice.
 */

namespace magda::remote::handlers {

namespace {

juce::String text(const std::string& value) {
    return juce::String::fromUTF8(value.c_str());
}

juce::var blockJson(const ChatBlock& block) {
    auto* object = new juce::DynamicObject();
    object->setProperty("role", block.user ? "user" : "magda");
    object->setProperty("text", text(block.text));
    object->setProperty("dim", block.dim);
    object->setProperty("error", block.error);
    object->setProperty("target", text(block.target));
    return juce::var(object);
}

juce::var chatJson(const ChatView& view, bool withBlocks) {
    auto* object = new juce::DynamicObject();
    object->setProperty("available", view.available);
    object->setProperty("busy", view.busy);
    object->setProperty("activity", text(view.activity));
    object->setProperty("revision", static_cast<juce::int64>(view.revision));
    object->setProperty("target", text(view.target));
    object->setProperty("agent", text(view.agent));
    object->setProperty("status", text(view.status));
    object->setProperty("unchanged", !withBlocks);
    if (withBlocks) {
        std::vector<juce::var> blocks;
        blocks.reserve(view.blocks.size());
        for (const auto& block : view.blocks)
            blocks.push_back(blockJson(block));
        object->setProperty("blocks", toJsonArray(blocks));
    }
    return juce::var(object);
}

juce::var stringsJson(const std::vector<std::string>& values) {
    std::vector<juce::var> items;
    items.reserve(values.size());
    for (const auto& value : values)
        items.emplace_back(text(value));
    return toJsonArray(items);
}

/// Never a key: only whether one is stored.
juce::var probeJson(const AiProbe& probe) {
    auto* object = new juce::DynamicObject();
    object->setProperty("state", text(probe.state));
    object->setProperty("message", text(probe.message));
    return juce::var(object);
}

juce::var aiSettingsJson(const AiSettings& settings) {
    auto* object = new juce::DynamicObject();
    object->setProperty("preset", text(settings.preset));
    object->setProperty("cloudPreset", text(settings.cloudPreset));

    std::vector<juce::var> presets;
    for (const auto& preset : settings.presets) {
        auto* item = new juce::DynamicObject();
        item->setProperty("id", text(preset.id));
        item->setProperty("name", text(preset.name));
        item->setProperty("hybrid", preset.hybrid);
        presets.emplace_back(item);
    }
    object->setProperty("presets", toJsonArray(presets));

    std::vector<juce::var> providers;
    for (const auto& provider : settings.providers) {
        auto* item = new juce::DynamicObject();
        item->setProperty("id", text(provider.id));
        item->setProperty("name", text(provider.name));
        item->setProperty("hasKey", provider.hasKey);
        item->setProperty("models", stringsJson(provider.models));
        item->setProperty("test", probeJson(provider.test));
        providers.emplace_back(item);
    }
    object->setProperty("providers", toJsonArray(providers));
    object->setProperty("agentProviders", stringsJson(settings.agentProviders));

    std::vector<juce::var> agents;
    for (const auto& agent : settings.agents) {
        auto* item = new juce::DynamicObject();
        item->setProperty("role", text(agent.role));
        item->setProperty("provider", text(agent.provider));
        item->setProperty("model", text(agent.model));
        agents.emplace_back(item);
    }
    object->setProperty("agents", toJsonArray(agents));

    auto* server = new juce::DynamicObject();
    server->setProperty("url", text(settings.localServerUrl));
    server->setProperty("model", text(settings.localServerModel));
    server->setProperty("hasKey", settings.localServerHasKey);
    server->setProperty("probe", probeJson(settings.localServerProbe));
    server->setProperty("models", stringsJson(settings.localServerModels));
    object->setProperty("localServer", juce::var(server));

    auto* embedded = new juce::DynamicObject();
    embedded->setProperty("path", text(settings.embeddedModelPath));
    embedded->setProperty("loaded", settings.embeddedModelLoaded);
    embedded->setProperty("loading", settings.embeddedModelLoading);
    embedded->setProperty("error", text(settings.embeddedModelError));
    object->setProperty("embeddedModel", juce::var(embedded));

    object->setProperty("toolLoop", settings.toolLoop);
    return juce::var(object);
}

HandlerResult noAiSettings() {
    return HandlerResult::fail(ErrorCode::Conflict,
                               "the AI settings are not available in this MAGDA");
}

std::optional<std::string> optionalText(const juce::var& input, const char* key) {
    if (!has(input, key))
        return std::nullopt;
    return input[key].toString().trim().toStdString();
}

HandlerResult notRunning() {
    return HandlerResult::fail(ErrorCode::Conflict, "the AI console is not available in this MAGDA");
}

}  // namespace

HandlerResult chatGet(MagdaApi& api, const juce::var& input, const RequestContext&) {
    const auto view = api.chat().chat();
    const bool unchanged = view.available && has(input, "sinceRevision") &&
                           static_cast<juce::int64>(input["sinceRevision"]) == view.revision;
    return HandlerResult::ok(chatJson(view, !unchanged));
}

HandlerResult chatListCommands(MagdaApi& api, const juce::var&, const RequestContext&) {
    std::vector<juce::var> commands;
    for (const auto& command : api.chat().commands()) {
        auto* object = new juce::DynamicObject();
        object->setProperty("name", text(command.name));
        object->setProperty("description", text(command.description));
        object->setProperty("usage", text(command.usage));
        commands.emplace_back(object);
    }
    auto* result = new juce::DynamicObject();
    result->setProperty("commands", toJsonArray(commands));
    return HandlerResult::ok(juce::var(result));
}

HandlerResult chatSend(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& chat = api.chat();
    const auto line = input["text"].toString().trim();
    if (line.isEmpty())
        return HandlerResult::fail(ErrorCode::ValidationFailed, "there is nothing to send");
    const auto before = chat.chat();
    if (!before.available)
        return notRunning();
    if (before.busy)
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "MAGDA is still answering; stop that first (chat.cancel)");
    if (const auto refusal = chat.send(line.toStdString()); !refusal.empty())
        return HandlerResult::fail(ErrorCode::Conflict, text(refusal));
    return HandlerResult::ok(chatJson(chat.chat(), true));
}

HandlerResult chatCancel(MagdaApi& api, const juce::var&, const RequestContext&) {
    auto& chat = api.chat();
    const auto before = chat.chat();
    if (!before.available)
        return notRunning();
    if (!before.busy)
        return HandlerResult::unchanged(chatJson(before, true));
    chat.cancel();
    return HandlerResult::ok(chatJson(chat.chat(), true));
}

HandlerResult chatClear(MagdaApi& api, const juce::var&, const RequestContext&) {
    auto& chat = api.chat();
    if (!chat.chat().available)
        return notRunning();
    chat.clear();
    return HandlerResult::ok(chatJson(chat.chat(), true));
}

HandlerResult aiGetSettings(MagdaApi& api, const juce::var&, const RequestContext&) {
    const auto settings = api.chat().aiSettings();
    if (!settings)
        return noAiSettings();
    return HandlerResult::ok(aiSettingsJson(*settings));
}

HandlerResult aiUpdateSettings(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& chat = api.chat();
    if (!chat.aiSettings())
        return noAiSettings();

    AiSettingsPatch patch;
    patch.preset = optionalText(input, "preset");
    patch.cloudPreset = optionalText(input, "cloudPreset");
    if (const auto* agents = input["agents"].getArray())
        for (const auto& agent : *agents)
            patch.agents.push_back({agent["role"].toString().toStdString(),
                                    agent["provider"].toString().toStdString(),
                                    agent["model"].toString().trim().toStdString()});
    if (const auto* keys = input["keys"].getArray())
        for (const auto& key : *keys)
            patch.keys.emplace_back(key["provider"].toString().toStdString(),
                                    key["key"].toString().trim().toStdString());
    if (const auto server = input["localServer"]; server.isObject()) {
        patch.localServerUrl = optionalText(server, "url");
        patch.localServerModel = optionalText(server, "model");
        patch.localServerKey = optionalText(server, "key");
    }
    patch.embeddedModelPath = optionalText(input, "embeddedModelPath");
    if (has(input, "toolLoop"))
        patch.toolLoop = readBool(input, "toolLoop");

    if (patch.preset && !patch.agents.empty())
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "a preset sets every agent: send preset or agents, not both");
    if (const auto problem = chat.updateAiSettings(patch); !problem.empty())
        return HandlerResult::fail(ErrorCode::ValidationFailed, text(problem));
    const auto after = chat.aiSettings();
    return after ? HandlerResult::ok(aiSettingsJson(*after)) : noAiSettings();
}

HandlerResult aiSetEmbeddedModelLoaded(MagdaApi& api, const juce::var& input,
                                       const RequestContext&) {
    auto& chat = api.chat();
    const auto before = chat.aiSettings();
    if (!before)
        return noAiSettings();
    const bool loaded = readBool(input, "loaded");
    const bool inMemory = before->embeddedModelLoaded || before->embeddedModelLoading;
    if (loaded == inMemory)
        return HandlerResult::unchanged(aiSettingsJson(*before));
    if (const auto problem = chat.setEmbeddedModelLoaded(loaded); !problem.empty())
        return HandlerResult::fail(ErrorCode::Conflict, text(problem));
    const auto after = chat.aiSettings();
    return after ? HandlerResult::ok(aiSettingsJson(*after)) : noAiSettings();
}

HandlerResult aiTestProvider(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& chat = api.chat();
    const auto before = chat.aiSettings();
    if (!before)
        return noAiSettings();
    const auto provider = input["provider"].toString().toStdString();
    if (std::ranges::none_of(before->providers,
                             [&provider](const AiProvider& known) { return known.id == provider; }))
        return HandlerResult::fail(ErrorCode::NotFound,
                                   "there is no provider " + text(provider) + " to keep a key for");
    if (const auto problem = chat.testAiProvider(provider, optionalText(input, "key"));
        !problem.empty())
        return HandlerResult::fail(ErrorCode::ValidationFailed, text(problem));
    const auto after = chat.aiSettings();
    return after ? HandlerResult::ok(aiSettingsJson(*after)) : noAiSettings();
}

HandlerResult aiProbeLocalServer(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& chat = api.chat();
    if (!chat.aiSettings())
        return noAiSettings();
    if (const auto problem =
            chat.probeLocalServer(optionalText(input, "url"), optionalText(input, "key"));
        !problem.empty())
        return HandlerResult::fail(ErrorCode::ValidationFailed, text(problem));
    const auto after = chat.aiSettings();
    return after ? HandlerResult::ok(aiSettingsJson(*after)) : noAiSettings();
}

}  // namespace magda::remote::handlers
