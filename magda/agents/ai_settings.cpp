// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ai_settings.hpp"

#include <juce_core/juce_core.h>
#include <juce_llm/juce_llm.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

#include "../daw/core/LLMClientProvider.hpp"
#include "llama_model_manager.hpp"
#include "llm_presets.hpp"

namespace magda {

namespace {

struct CloudProvider {
    const char* id;  // also the key its credential is stored under
    const char* name;
    std::vector<std::string> models;
};

/// The providers of Settings > AI > Providers, with the models its Advanced grid offers.
const std::vector<CloudProvider>& cloudProviders() {
    namespace m = model;
    static const std::vector<CloudProvider> providers = {
        {provider::OPENAI_CHAT,
         "OpenAI",
         {m::GPT_5_6_SOL, m::GPT_5_6_TERRA, m::GPT_5_6_LUNA, m::GPT_5_5_PRO, m::GPT_5_5,
          m::GPT_5_4_PRO, m::GPT_5_4, m::GPT_5_4_MINI, m::GPT_5_4_NANO, m::GPT_5_2, m::GPT_5_1,
          m::GPT_5, m::GPT_5_MINI, m::GPT_5_NANO, m::O3_PRO, m::O3, m::GPT_4_1, m::GPT_4_1_MINI}},
        {provider::ANTHROPIC,
         "Anthropic",
         {m::CLAUDE_FABLE_5, m::CLAUDE_OPUS_5_5, m::CLAUDE_OPUS_5, m::CLAUDE_OPUS_4_8,
          m::CLAUDE_OPUS_4_7, m::CLAUDE_SONNET_5, m::CLAUDE_SONNET_4_6, m::CLAUDE_HAIKU}},
        {provider::GEMINI,
         "Gemini",
         {m::GEMINI_3_5_FLASH, m::GEMINI_3_1_PRO, m::GEMINI_3_1_FLASH, m::GEMINI_3_1_FLASH_LITE,
          m::GEMINI_2_5_PRO, m::GEMINI_2_5_FLASH}},
        {provider::DEEPSEEK, "DeepSeek", {m::DEEPSEEK_V4_PRO, m::DEEPSEEK_V4_FLASH}},
        {provider::OPENROUTER, "OpenRouter", {m::LLAMA_70B}},
    };
    return providers;
}

const std::array<const char*, 7>& roles() {
    static const std::array<const char*, 7> all = {role::COMMAND,    role::MUSIC, role::FAUST,
                                                   role::CHORD,      role::CONTROLLER,
                                                   role::THEME,      role::CUSTOM};
    return all;
}

bool isLocalProvider(const std::string& id) {
    return id == provider::LLAMA_LOCAL || id == provider::LOCAL_SERVER ||
           id == provider::FAST_INFERENCE;
}

bool isCloudProvider(const std::string& id) {
    return id == provider::OPENAI_RESPONSES ||
           std::ranges::any_of(cloudProviders(), [&](const auto& p) { return id == p.id; });
}

/// A Hybrid preset is built as the settings page builds it, from a cloud preset: its own
/// table is not what is applied.
bool isHybridPreset(const LLMPreset& preset) {
    return preset.id.starts_with("hybrid_");
}

bool isCloudPreset(const LLMPreset& preset) {
    return preset.id.starts_with("cloud_");
}

/// OpenAI's two ways in are one provider to the user.
std::string providerFamily(const std::string& id) {
    return id == provider::OPENAI_RESPONSES ? std::string(provider::OPENAI_CHAT) : id;
}

/// The cloud preset whose provider the music agent is on; empty when it is on none.
std::string cloudPresetOf(const Config& config) {
    const auto music = providerFamily(config.getAgentLLMConfig(role::MUSIC).provider);
    for (const auto& preset : getBuiltInPresets()) {
        if (!isCloudPreset(preset))
            continue;
        const auto agent = preset.agents.find(role::MUSIC);
        if (agent != preset.agents.end() && providerFamily(agent->second.provider) == music)
            return preset.id;
    }
    return {};
}

/// The small model a provider's key is tried with, as Settings > AI > Providers tries it.
const char* testModelOf(const std::string& providerId) {
    if (providerId == provider::OPENAI_CHAT)
        return model::GPT_4_1_MINI;
    if (providerId == provider::ANTHROPIC)
        return model::CLAUDE_HAIKU;
    if (providerId == provider::GEMINI)
        return model::GEMINI_FLASH;
    if (providerId == provider::DEEPSEEK)
        return model::DEEPSEEK_CHAT;
    if (providerId == provider::OPENROUTER)
        return model::LLAMA_70B;
    return nullptr;
}

AiProbe requestProvider(const Config::AgentLLMConfig& llm) {
    const auto client = llm::LLMClientFactory::create(toLLMProviderConfig(llm));
    llm::Request request;
    request.systemPrompt = "Reply OK.";
    request.userMessage = "ping";
    request.temperature = 0.0f;
    const auto response = client->sendRequest(request);
    if (response.success)
        return {"ok", ("answered in " + juce::String(response.wallSeconds, 1) + " s").toStdString()};
    return {"failed", juce::String(response.error).substring(0, 300).toStdString()};
}

LocalServerModels requestLocalServer(const std::string& rawUrl, const std::string& key) {
    LocalServerModels result;
    const auto base = juce::String(normalizeOpenAIBaseUrl(rawUrl));
    if (base.isEmpty()) {
        result.error = "the local server has no address";
        return result;
    }

    int statusCode = 0;
    const juce::String headers =
        key.empty() ? juce::String() : "Authorization: Bearer " + juce::String(key);
    const auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                             .withConnectionTimeoutMs(5000)
                             .withStatusCode(&statusCode)
                             .withExtraHeaders(headers);
    const auto stream = juce::URL(base + "/models").createInputStream(options);
    if (stream == nullptr) {
        result.error = "the server did not answer at " + base.toStdString();
        return result;
    }
    if (statusCode < 200 || statusCode >= 300) {
        result.error = "the server answered HTTP " + std::to_string(statusCode);
        return result;
    }

    const auto parsed = juce::JSON::parse(stream->readEntireStreamAsString());
    if (const auto* listed = parsed["data"].getArray())
        for (const auto& item : *listed)
            if (const auto id = item["id"].toString(); id.isNotEmpty())
                result.models.push_back(id.toStdString());
    result.ok = true;
    return result;
}

/// What the questions put to providers and to the local server came to. Never destroyed:
/// a request may still be on its way when the application ends.
struct Probes {
    std::mutex mutex;
    std::condition_variable idle;
    int running = 0;
    std::map<std::string, AiProbe> providers;
    /// Which question an answer belongs to: only the last one asked is kept.
    std::map<std::string, int> providerAsked;
    AiProbe localServer;
    int localServerAsked = 0;
    std::vector<std::string> localServerModels;
    AiProviderRequest providerRequest;
    LocalServerRequest localServerRequest;
};

Probes& probes() {
    static auto* const all = new Probes();
    return *all;
}

bool isKnownRole(const std::string& name) {
    return std::ranges::any_of(roles(), [&](const char* role) { return name == role; });
}

std::mutex& loadMutex() {
    static std::mutex mutex;
    return mutex;
}
std::string& loadError() {
    static std::string error;
    return error;
}
std::atomic<bool>& loadRequested() {
    static std::atomic<bool> requested{false};
    return requested;
}

}  // namespace

AiSettings readAiSettings(const Config& config) {
    AiSettings settings;
    settings.preset = config.getAIPreset();
    for (const auto& preset : getBuiltInPresets())
        settings.presets.push_back({preset.id, preset.displayName, isHybridPreset(preset)});
    settings.cloudPreset = cloudPresetOf(config);

    for (const auto& provider : cloudProviders())
        settings.providers.push_back({provider.id, provider.name,
                                      !config.getAICredential(provider.id).empty(),
                                      provider.models,
                                      {}});
    {
        auto& asked = probes();
        const std::lock_guard lock(asked.mutex);
        for (auto& provider : settings.providers)
            if (const auto test = asked.providers.find(provider.id);
                test != asked.providers.end())
                provider.test = test->second;
        settings.localServerProbe = asked.localServer;
        settings.localServerModels = asked.localServerModels;
    }

    settings.agentProviders = {provider::OPENAI_CHAT, provider::OPENAI_RESPONSES,
                               provider::ANTHROPIC,   provider::GEMINI,
                               provider::DEEPSEEK,    provider::OPENROUTER,
                               provider::LLAMA_LOCAL, provider::LOCAL_SERVER,
                               provider::FAST_INFERENCE};

    for (const char* role : roles()) {
        const auto llm = config.getAgentLLMConfig(role);
        settings.agents.push_back({role, llm.provider, llm.model});
    }

    const auto url = config.getLocalServerUrl();
    settings.localServerUrl = url.empty() ? std::string(DEFAULT_LOCAL_SERVER_URL) : url;
    settings.localServerModel = config.getLocalServerModel();
    settings.localServerHasKey = !config.getLocalServerApiKey().empty();

    auto& manager = LlamaModelManager::getInstance();
    settings.embeddedModelPath = config.getLocalModelPath();
    settings.embeddedModelLoaded = manager.isLoaded();
    settings.embeddedModelLoading = loadRequested().load() || manager.isLoading();
    {
        const std::lock_guard lock(loadMutex());
        settings.embeddedModelError = loadError();
    }

    settings.toolLoop = config.getAgentToolLoopEnabled();
    return settings;
}

std::string applyAiSettings(Config& config, const AiSettingsPatch& patch) {
    // ---- check everything first ----
    const LLMPreset* preset = nullptr;
    const LLMPreset* cloud = nullptr;
    if (patch.preset) {
        preset = findPreset(*patch.preset);
        if (preset == nullptr)
            return "unknown preset: " + *patch.preset;
        if (!patch.agents.empty())
            return "a preset sets every agent: send preset or agents, not both";
    }
    if (preset != nullptr && isHybridPreset(*preset)) {
        const auto id = patch.cloudPreset.value_or(cloudPresetOf(config));
        if (id.empty())
            return "a Hybrid preset needs cloudPreset: the cloud preset its agents come from";
        cloud = findPreset(id);
        if (cloud == nullptr || !isCloudPreset(*cloud))
            return "unknown cloud preset: " + id;
    } else if (patch.cloudPreset) {
        return "cloudPreset goes with a Hybrid preset only";
    }

    std::map<std::string, Config::AgentLLMConfig> agents;
    for (const auto& agent : patch.agents) {
        if (!isKnownRole(agent.role))
            return "unknown agent: " + agent.role;
        if (agents.contains(agent.role))
            return "the agent " + agent.role + " is given twice";
        if (!isLocalProvider(agent.provider) && !isCloudProvider(agent.provider))
            return "unknown provider: " + agent.provider;
        if (agent.provider == provider::FAST_INFERENCE && agent.role != role::COMMAND)
            return "the fast command model answers commands only, not the agent " + agent.role;

        Config::AgentLLMConfig llm;
        llm.provider = agent.provider;
        if (isLocalProvider(agent.provider)) {
            // The embedded model and the local server carry their one model themselves.
            llm.model.clear();
        } else {
            if (agent.model.empty())
                return "the agent " + agent.role + " needs a model";
            llm.model = agent.model;
            // gpt-5* and the o-series answer only through the Responses API.
            if (llm.provider == provider::OPENAI_CHAT &&
                requiresOpenAIResponsesAPI(juce::String(llm.model)))
                llm.provider = provider::OPENAI_RESPONSES;
        }
        agents[agent.role] = llm;
    }

    for (std::size_t i = 0; i < patch.keys.size(); ++i) {
        const auto& id = patch.keys[i].first;
        if (id == provider::OPENAI_RESPONSES)
            return std::string("OpenAI has one key, stored under ") + provider::OPENAI_CHAT;
        if (std::ranges::none_of(cloudProviders(), [&](const auto& p) { return id == p.id; }))
            return "no key is kept for the provider " + id;
        for (std::size_t j = 0; j < i; ++j)
            if (patch.keys[j].first == id)
                return "the provider " + id + " is given twice";
    }

    if (patch.localServerUrl && !patch.localServerUrl->empty() &&
        !patch.localServerUrl->starts_with("http://") &&
        !patch.localServerUrl->starts_with("https://"))
        return "the local server's address must start with http:// or https://";

    if (patch.embeddedModelPath && !patch.embeddedModelPath->empty()) {
        const auto path = juce::String::fromUTF8(patch.embeddedModelPath->c_str());
        if (!juce::File::isAbsolutePath(path) || !juce::File(path).existsAsFile())
            return "there is no such model file: " + *patch.embeddedModelPath;
    }

    // ---- then change ----
    if (preset != nullptr) {
        std::map<std::string, Config::AgentLLMConfig> all;
        // Keys come from the providers' credentials.
        const auto take = [&all](const LLMPreset& from, const char* role) {
            if (const auto agent = from.agents.find(role); agent != from.agents.end()) {
                all[role] = agent->second;
                all[role].apiKey.clear();
            }
        };
        if (cloud != nullptr) {
            // As Settings > AI builds a Hybrid setup: the music and controller agents on
            // the cloud; commands there too for speed, on the embedded model otherwise.
            take(*cloud, role::MUSIC);
            take(*cloud, role::CONTROLLER);
            if (preset->id == preset::HYBRID_SPEED) {
                take(*cloud, role::COMMAND);
            } else {
                Config::AgentLLMConfig embedded;
                embedded.provider = provider::LLAMA_LOCAL;
                all[role::COMMAND] = embedded;
            }
        } else {
            for (const auto& agent : preset->agents)
                take(*preset, agent.first.c_str());
        }
        // A role the table leaves out takes the music agent's tier.
        if (const auto music = all.find(role::MUSIC); music != all.end())
            for (const char* role : {role::FAUST, role::CHORD, role::THEME, role::CUSTOM})
                all.try_emplace(role, music->second);
        for (const auto& [role, llm] : all)
            config.setAgentLLMConfig(role, llm);
        config.setAIPreset(preset->id);
    }

    if (!agents.empty()) {
        // The other agents keep what they resolve to now, written out so that the
        // "advanced" preset holds every role itself.
        for (const char* role : roles())
            if (!agents.contains(role))
                config.setAgentLLMConfig(role, config.getAgentLLMConfig(role));
        for (const auto& [role, llm] : agents)
            config.setAgentLLMConfig(role, llm);
        config.setAIPreset(preset::ADVANCED);
    }

    for (const auto& [id, key] : patch.keys)
        config.setAICredential(id, key);

    if (patch.localServerUrl)
        config.setLocalServerUrl(*patch.localServerUrl);
    if (patch.localServerModel)
        config.setLocalServerModel(*patch.localServerModel);
    if (patch.localServerKey)
        config.setLocalServerApiKey(*patch.localServerKey);
    if (patch.embeddedModelPath) {
        if (*patch.embeddedModelPath != config.getLocalModelPath()) {
            // What went wrong with the file before says nothing about this one.
            const std::lock_guard lock(loadMutex());
            loadError().clear();
        }
        config.setLocalModelPath(*patch.embeddedModelPath);
    }
    if (patch.toolLoop)
        config.setAgentToolLoopEnabled(*patch.toolLoop);
    return {};
}

std::string setEmbeddedModelLoaded(const Config& config, bool loaded) {
    auto& manager = LlamaModelManager::getInstance();
    const bool loading = loadRequested().load() || manager.isLoading();

    if (!loaded) {
        if (loading)
            return "the model is still loading";
        manager.unloadModel();
        return {};
    }
    if (loading || manager.isLoaded())
        return {};

    LlamaModelManager::Config model;
    model.modelPath = config.getLocalModelPath();
    if (model.modelPath.empty())
        return "no model file is set (embeddedModelPath)";
    if (const auto cpu = LlamaModelManager::currentCpuCompatibilityError(); !cpu.empty())
        return cpu;
    model.gpuLayers = config.getLocalLlamaGpuLayers();
    model.contextSize = config.getLocalLlamaContextSize();

    {
        const std::lock_guard lock(loadMutex());
        loadError().clear();
    }
    loadRequested() = true;
    std::thread([model] {
        std::string error;
        const bool ok = LlamaModelManager::getInstance().loadModel(model, &error);
        {
            const std::lock_guard lock(loadMutex());
            loadError() = ok ? std::string() : error.empty() ? "the model could not be loaded" : error;
        }
        loadRequested() = false;
    }).detach();
    return {};
}

std::string testAiProvider(const Config& config, const std::string& providerId,
                           const std::optional<std::string>& key) {
    const char* testModel = testModelOf(providerId);
    if (testModel == nullptr)
        return providerId == provider::OPENAI_RESPONSES
                   ? std::string("OpenAI has one key, tested as ") + provider::OPENAI_CHAT
                   : "no key is kept for the provider " + providerId;

    Config::AgentLLMConfig llm;
    llm.provider = providerId;
    llm.model = testModel;
    llm.apiKey = key && !key->empty() ? *key : config.getAICredential(providerId);
    if (llm.apiKey.empty())
        return "the provider " + providerId + " has no key to test";

    auto& asked = probes();
    AiProviderRequest request;
    int question = 0;
    {
        const std::lock_guard lock(asked.mutex);
        if (asked.providers[providerId].state == "running")
            return {};
        asked.providers[providerId] = {"running", {}};
        question = ++asked.providerAsked[providerId];
        request = asked.providerRequest ? asked.providerRequest : AiProviderRequest(requestProvider);
        ++asked.running;
    }
    std::thread([&asked, request, llm, providerId, question] {
        auto answer = request(llm);
        const std::lock_guard lock(asked.mutex);
        if (asked.providerAsked[providerId] == question)
            asked.providers[providerId] = std::move(answer);
        --asked.running;
        asked.idle.notify_all();
    }).detach();
    return {};
}

std::string probeLocalServer(const Config& config, const std::optional<std::string>& url,
                             const std::optional<std::string>& key) {
    auto address = url && !url->empty() ? *url : config.getLocalServerUrl();
    if (address.empty())
        address = DEFAULT_LOCAL_SERVER_URL;
    if (!address.starts_with("http://") && !address.starts_with("https://"))
        return "the local server's address must start with http:// or https://";
    const auto token = key ? *key : config.getLocalServerApiKey();

    auto& asked = probes();
    LocalServerRequest request;
    int question = 0;
    {
        const std::lock_guard lock(asked.mutex);
        asked.localServer = {"running", {}};
        question = ++asked.localServerAsked;
        request =
            asked.localServerRequest ? asked.localServerRequest : LocalServerRequest(requestLocalServer);
        ++asked.running;
    }
    std::thread([&asked, request, address, token, question] {
        auto answer = request(address, token);
        const std::lock_guard lock(asked.mutex);
        // Another address may have been asked meanwhile: its answer is the one to keep.
        if (asked.localServerAsked == question) {
            const auto count = answer.models.size();
            asked.localServer = answer.ok ? AiProbe{"ok", std::to_string(count) +
                                                              (count == 1 ? " model" : " models")}
                                          : AiProbe{"failed", answer.error};
            asked.localServerModels = answer.ok ? std::move(answer.models)
                                                : std::vector<std::string>{};
        }
        --asked.running;
        asked.idle.notify_all();
    }).detach();
    return {};
}

void setAiProviderRequest(AiProviderRequest request) {
    auto& asked = probes();
    const std::lock_guard lock(asked.mutex);
    asked.providerRequest = std::move(request);
    asked.providers.clear();
}

void setLocalServerRequest(LocalServerRequest request) {
    auto& asked = probes();
    const std::lock_guard lock(asked.mutex);
    asked.localServerRequest = std::move(request);
    asked.localServer = {};
    asked.localServerModels.clear();
}

bool waitForAiProbes(int timeoutMs) {
    auto& asked = probes();
    std::unique_lock lock(asked.mutex);
    return asked.idle.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                               [&asked] { return asked.running == 0; });
}

}  // namespace magda
