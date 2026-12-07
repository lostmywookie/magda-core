// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <map>
#include <string>

#include "magda/agents/ai_settings.hpp"
#include "magda/daw/core/Config.hpp"
#include "magda/daw/core/LLMClientProvider.hpp"

using namespace magda;

namespace {

/// The settings live in the one Config; a test leaves it as it found it and never saves.
class AiConfigGuard {
  public:
    AiConfigGuard()
        : config_(Config::getInstance()), preset_(config_.getAIPreset()),
          credentials_(config_.getAllAICredentials()), serverUrl_(config_.getLocalServerUrl()),
          serverModel_(config_.getLocalServerModel()), serverKey_(config_.getLocalServerApiKey()),
          modelPath_(config_.getLocalModelPath()), toolLoop_(config_.getAgentToolLoopEnabled()) {
        for (const char* role : kRoles)
            agents_[role] = config_.getAgentInferenceConfig(role);
        // A clean slate, whatever the machine's own config holds.
        for (const auto& [provider, key] : credentials_)
            config_.setAICredential(provider, "");
        config_.setLocalServerUrl("");
        config_.setLocalServerModel("");
        config_.setLocalServerApiKey("");
        config_.setLocalModelPath("");
        config_.setAgentToolLoopEnabled(false);
        REQUIRE(applyAiSettings(config_, {.preset = "local_embedded"}).empty());
    }
    ~AiConfigGuard() {
        config_.setAIPreset(preset_);
        for (const auto& [role, agent] : agents_)
            config_.setAgentInferenceConfig(role, agent);
        for (const auto& [provider, key] : config_.getAllAICredentials())
            if (!credentials_.contains(provider))
                config_.setAICredential(provider, "");
        for (const auto& [provider, key] : credentials_)
            config_.setAICredential(provider, key);
        config_.setLocalServerUrl(serverUrl_);
        config_.setLocalServerModel(serverModel_);
        config_.setLocalServerApiKey(serverKey_);
        config_.setLocalModelPath(modelPath_);
        config_.setAgentToolLoopEnabled(toolLoop_);
    }

    Config& config() {
        return config_;
    }

  private:
    static constexpr const char* kRoles[] = {role::COMMAND,    role::MUSIC, role::FAUST,
                                             role::CHORD,      role::CONTROLLER,
                                             role::THEME,      role::CUSTOM};
    Config& config_;
    std::string preset_;
    std::map<std::string, std::string> credentials_;
    std::string serverUrl_;
    std::string serverModel_;
    std::string serverKey_;
    std::string modelPath_;
    bool toolLoop_;
    std::map<std::string, Config::AgentInferenceConfig> agents_;
};

const AiAgent& agentOf(const AiSettings& settings, const std::string& role) {
    const auto it =
        std::ranges::find_if(settings.agents, [&](const auto& agent) { return agent.role == role; });
    REQUIRE(it != settings.agents.end());
    return *it;
}

const AiProvider& providerOf(const AiSettings& settings, const std::string& id) {
    const auto it = std::ranges::find_if(settings.providers,
                                         [&](const auto& provider) { return provider.id == id; });
    REQUIRE(it != settings.providers.end());
    return *it;
}

}  // namespace

TEST_CASE("the AI settings read as presets, providers and an agent per kind of work",
          "[ai_settings][remote]") {
    AiConfigGuard guard;
    const auto settings = readAiSettings(guard.config());

    REQUIRE(settings.preset == preset::LOCAL_EMBEDDED);
    REQUIRE(settings.presets.size() == 7);
    REQUIRE(std::ranges::none_of(settings.presets, [](const auto& preset) {
        return preset.id.starts_with("hybrid_");
    }));
    REQUIRE(settings.providers.size() == 5);
    REQUIRE(std::ranges::none_of(settings.providers, &AiProvider::hasKey));
    REQUIRE_FALSE(providerOf(settings, provider::ANTHROPIC).models.empty());
    REQUIRE(settings.agents.size() == 7);
    REQUIRE(agentOf(settings, role::MUSIC).provider == provider::LLAMA_LOCAL);
    REQUIRE(agentOf(settings, role::THEME).provider == provider::LLAMA_LOCAL);
    // No address set: the one a local server is looked for at.
    REQUIRE(settings.localServerUrl == DEFAULT_LOCAL_SERVER_URL);
    REQUIRE_FALSE(settings.localServerHasKey);
    REQUIRE_FALSE(settings.toolLoop);
}

TEST_CASE("a preset sets every agent", "[ai_settings][remote]") {
    AiConfigGuard guard;
    auto& config = guard.config();

    REQUIRE(applyAiSettings(config, {.preset = "cloud_anthropic"}).empty());
    const auto settings = readAiSettings(config);
    REQUIRE(settings.preset == preset::CLOUD_ANTHROPIC);
    REQUIRE(agentOf(settings, role::COMMAND).model == model::CLAUDE_SONNET);
    REQUIRE(agentOf(settings, role::MUSIC).model == model::CLAUDE_OPUS);
    // The roles the table leaves out take the music agent's tier.
    REQUIRE(agentOf(settings, role::THEME).provider == provider::ANTHROPIC);
    REQUIRE(agentOf(settings, role::THEME).model == model::CLAUDE_OPUS);
    REQUIRE(agentOf(settings, role::CUSTOM).model == model::CLAUDE_OPUS);
    REQUIRE(config.getAgentLLMConfig(role::MUSIC).apiKey.empty());

    REQUIRE(applyAiSettings(config, {.preset = "nope"}) == "unknown preset: nope");
    // The Hybrid presets are the settings page's own making, not a table to apply.
    REQUIRE_FALSE(applyAiSettings(config, {.preset = "hybrid_speed"}).empty());
    REQUIRE(config.getAIPreset() == preset::CLOUD_ANTHROPIC);
}

TEST_CASE("agents set one by one make the preset advanced", "[ai_settings][remote]") {
    AiConfigGuard guard;
    auto& config = guard.config();
    REQUIRE(applyAiSettings(config, {.preset = "cloud_anthropic"}).empty());

    AiSettingsPatch patch;
    patch.agents = {{role::COMMAND, provider::OPENAI_CHAT, "gpt-5-mini"},
                    {role::CHORD, provider::LOCAL_SERVER, "ignored"},
                    {role::FAUST, provider::OPENAI_CHAT, "gpt-4.1"}};
    REQUIRE(applyAiSettings(config, patch).empty());

    const auto settings = readAiSettings(config);
    REQUIRE(settings.preset == preset::ADVANCED);
    // gpt-5* answers only through the Responses API.
    REQUIRE(agentOf(settings, role::COMMAND).provider == provider::OPENAI_RESPONSES);
    REQUIRE(agentOf(settings, role::COMMAND).model == "gpt-5-mini");
    REQUIRE(agentOf(settings, role::FAUST).provider == provider::OPENAI_CHAT);
    // A local provider carries its one model itself.
    REQUIRE(agentOf(settings, role::CHORD).provider == provider::LOCAL_SERVER);
    REQUIRE(agentOf(settings, role::CHORD).model.empty());
    // The agents not named keep what they had.
    REQUIRE(agentOf(settings, role::MUSIC).model == model::CLAUDE_OPUS);
    REQUIRE(agentOf(settings, role::THEME).model == model::CLAUDE_OPUS);

    const auto refused = [&](AiAgent agent) {
        AiSettingsPatch bad;
        bad.agents = {{role::MUSIC, provider::GEMINI, "gemini-2.5-pro"}, std::move(agent)};
        return applyAiSettings(config, bad);
    };
    REQUIRE(refused({"drums", provider::GEMINI, "x"}) == "unknown agent: drums");
    REQUIRE(refused({role::CHORD, "mistral", "x"}) == "unknown provider: mistral");
    REQUIRE(refused({role::CHORD, provider::ANTHROPIC, ""}) == "the agent chord needs a model");
    REQUIRE_FALSE(refused({role::CHORD, provider::FAST_INFERENCE, ""}).empty());
    REQUIRE_FALSE(refused({role::MUSIC, provider::ANTHROPIC, "x"}).empty());  // given twice
    // A refused change changed nothing, the valid half included.
    REQUIRE(config.getAgentLLMConfig(role::MUSIC).provider == provider::ANTHROPIC);

    AiSettingsPatch fast;
    fast.agents = {{role::COMMAND, provider::FAST_INFERENCE, ""}};
    REQUIRE(applyAiSettings(config, fast).empty());
    REQUIRE(config.getAgentLLMConfig(role::COMMAND).provider == provider::FAST_INFERENCE);

    AiSettingsPatch both;
    both.preset = "cloud_gemini";
    both.agents = {{role::MUSIC, provider::GEMINI, "gemini-2.5-pro"}};
    REQUIRE_FALSE(applyAiSettings(config, both).empty());
    REQUIRE(config.getAIPreset() == preset::ADVANCED);
}

TEST_CASE("a key is stored or forgotten, and read back only as being there",
          "[ai_settings][remote]") {
    AiConfigGuard guard;
    auto& config = guard.config();

    AiSettingsPatch store;
    store.keys = {{provider::ANTHROPIC, "sk-test-not-a-real-key"}};
    store.localServerKey = "server-key";
    REQUIRE(applyAiSettings(config, store).empty());
    REQUIRE(config.getAICredential(provider::ANTHROPIC) == "sk-test-not-a-real-key");
    auto settings = readAiSettings(config);
    REQUIRE(providerOf(settings, provider::ANTHROPIC).hasKey);
    REQUIRE_FALSE(providerOf(settings, provider::OPENAI_CHAT).hasKey);
    REQUIRE(settings.localServerHasKey);

    AiSettingsPatch forget;
    forget.keys = {{provider::ANTHROPIC, ""}};
    forget.localServerKey = "";
    REQUIRE(applyAiSettings(config, forget).empty());
    settings = readAiSettings(config);
    REQUIRE_FALSE(providerOf(settings, provider::ANTHROPIC).hasKey);
    REQUIRE_FALSE(settings.localServerHasKey);

    AiSettingsPatch responses;
    responses.keys = {{provider::OPENAI_RESPONSES, "k"}};
    REQUIRE_FALSE(applyAiSettings(config, responses).empty());
    AiSettingsPatch local;
    local.keys = {{provider::LLAMA_LOCAL, "k"}};
    REQUIRE(applyAiSettings(config, local) == "no key is kept for the provider llama_local");
    AiSettingsPatch twice;
    twice.keys = {{provider::GEMINI, "a"}, {provider::GEMINI, "b"}};
    REQUIRE_FALSE(applyAiSettings(config, twice).empty());
    REQUIRE(config.getAICredential(provider::GEMINI).empty());
}

TEST_CASE("the local server, the model file and the tool loop are checked before any is set",
          "[ai_settings][remote]") {
    AiConfigGuard guard;
    auto& config = guard.config();

    AiSettingsPatch server;
    server.localServerUrl = "http://127.0.0.1:1234/v1";
    server.localServerModel = "qwen2.5";
    server.toolLoop = true;
    REQUIRE(applyAiSettings(config, server).empty());
    auto settings = readAiSettings(config);
    REQUIRE(settings.localServerUrl == "http://127.0.0.1:1234/v1");
    REQUIRE(settings.localServerModel == "qwen2.5");
    REQUIRE(settings.toolLoop);

    // A bad address refuses the whole change: the tool loop stays on.
    AiSettingsPatch bad;
    bad.localServerUrl = "localhost:1234";
    bad.toolLoop = false;
    REQUIRE_FALSE(applyAiSettings(config, bad).empty());
    REQUIRE(config.getAgentToolLoopEnabled());
    REQUIRE(config.getLocalServerUrl() == "http://127.0.0.1:1234/v1");

    AiSettingsPatch missing;
    missing.embeddedModelPath = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                    .getChildFile("magda-no-such-model.gguf")
                                    .getFullPathName()
                                    .toStdString();
    REQUIRE(applyAiSettings(config, missing).starts_with("there is no such model file"));
    AiSettingsPatch relative;
    relative.embeddedModelPath = "model.gguf";
    REQUIRE_FALSE(applyAiSettings(config, relative).empty());
    REQUIRE(config.getLocalModelPath().empty());

    // No file set: nothing to load, and nothing in memory to let go.
    REQUIRE(setEmbeddedModelLoaded(config, true) == "no model file is set (embeddedModelPath)");
    REQUIRE(setEmbeddedModelLoaded(config, false).empty());
    settings = readAiSettings(config);
    REQUIRE_FALSE(settings.embeddedModelLoaded);
    REQUIRE_FALSE(settings.embeddedModelLoading);
}
