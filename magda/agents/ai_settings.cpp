// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ai_settings.hpp"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <atomic>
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

/// The Hybrid presets are built by the settings page from its own choices, not from the tables.
bool isOfferedPreset(const LLMPreset& preset) {
    return !preset.id.starts_with("hybrid_");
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
        if (isOfferedPreset(preset))
            settings.presets.push_back({preset.id, preset.displayName});

    for (const auto& provider : cloudProviders())
        settings.providers.push_back({provider.id, provider.name,
                                      !config.getAICredential(provider.id).empty(),
                                      provider.models});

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
    if (patch.preset) {
        preset = findPreset(*patch.preset);
        if (preset == nullptr || !isOfferedPreset(*preset))
            return "unknown preset: " + *patch.preset;
        if (!patch.agents.empty())
            return "a preset sets every agent: send preset or agents, not both";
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
        for (const auto& [role, llm] : preset->agents) {
            auto copy = llm;
            copy.apiKey.clear();  // keys come from the providers' credentials
            all[role] = copy;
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

}  // namespace magda
