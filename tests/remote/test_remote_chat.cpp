// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/daw/api/remote_service.hpp"

using namespace magda;
using namespace magda::remote;
using magda::test::fullyGrantedContext;
using magda::test::MockMagdaApi;

namespace {

/// The service asserts it runs on the JUCE message thread, and the test runner has
/// no MessageManager.
struct MessageThreadRelaxation {
    ScopedMessageThreadAssertionDisabler disabler;
};

juce::var emptyInput() {
    return juce::var(new juce::DynamicObject());
}

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [key, value] : fields)
        result->setProperty(key, value);
    return result;
}

juce::var list(std::initializer_list<juce::var> items) {
    juce::Array<juce::var> array;
    for (const auto& item : items)
        array.add(item);
    return array;
}

Response run(RemoteApiService& service, const juce::String& name, const juce::var& input,
             RequestContext context = fullyGrantedContext()) {
    Response captured;
    int completions = 0;
    service.dispatch(name, input, context, [&](Response response) {
        captured = std::move(response);
        ++completions;
    });
    REQUIRE(completions == 1);
    return captured;
}

bool matchesSchema(const Response& response, const char* operation) {
    return validateJson(response.result, OperationRegistry::instance().find(operation)->outputSchema)
        .empty();
}

int count(const Response& response, const char* field) {
    const auto* array = response.result[field].getArray();
    return array == nullptr ? -1 : array->size();
}

}  // namespace

TEST_CASE("chat.get reads the console's log, and only when it moved", "[remote][chat]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    api.chat_.blocks = {{true, "a bass line", false, false, "Bass"},
                        {false, "No API key", false, true, ""}};
    api.chat_.revision = 7;

    const auto first = run(service, "chat.get", emptyInput());
    REQUIRE(first.ok);
    REQUIRE(matchesSchema(first, "chat.get"));
    REQUIRE(static_cast<bool>(first.result["available"]));
    REQUIRE_FALSE(static_cast<bool>(first.result["busy"]));
    REQUIRE_FALSE(static_cast<bool>(first.result["unchanged"]));
    REQUIRE(static_cast<int>(first.result["revision"]) == 7);
    REQUIRE(first.result["status"].toString() == "Mock model");
    REQUIRE(count(first, "blocks") == 2);
    const auto& mine = first.result["blocks"][0];
    REQUIRE(mine["role"].toString() == "user");
    REQUIRE(mine["text"].toString() == "a bass line");
    REQUIRE(mine["target"].toString() == "Bass");
    const auto& answer = first.result["blocks"][1];
    REQUIRE(answer["role"].toString() == "magda");
    REQUIRE(static_cast<bool>(answer["error"]));

    // The revision the client holds: nothing to send again.
    const auto same = run(service, "chat.get", object({{"sinceRevision", 7}}));
    REQUIRE(same.ok);
    REQUIRE(matchesSchema(same, "chat.get"));
    REQUIRE(static_cast<bool>(same.result["unchanged"]));
    REQUIRE_FALSE(same.result.hasProperty("blocks"));

    const auto stale = run(service, "chat.get", object({{"sinceRevision", 6}}));
    REQUIRE_FALSE(static_cast<bool>(stale.result["unchanged"]));
    REQUIRE(count(stale, "blocks") == 2);

    // A MAGDA without a console says so instead of failing the read.
    api.chat_.available = false;
    const auto none = run(service, "chat.get", object({{"sinceRevision", 0}}));
    REQUIRE(none.ok);
    REQUIRE(matchesSchema(none, "chat.get"));
    REQUIRE_FALSE(static_cast<bool>(none.result["available"]));
    REQUIRE(count(none, "blocks") == 0);
}

TEST_CASE("chat.send hands a line to the console and answers its state", "[remote][chat]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto sent = run(service, "chat.send", object({{"text", "  four on the floor  "}}));
    REQUIRE(sent.ok);
    REQUIRE(matchesSchema(sent, "chat.send"));
    REQUIRE(api.chat_.sent == std::vector<std::string>{"four on the floor"});
    REQUIRE(static_cast<bool>(sent.result["busy"]));
    REQUIRE(sent.result["activity"].toString() == "Thinking");
    REQUIRE(count(sent, "blocks") == 2);
    REQUIRE(sent.result["blocks"][0]["text"].toString() == "four on the floor");
    REQUIRE(static_cast<bool>(sent.result["blocks"][1]["dim"]));

    // One request at a time: the second waits for a stop.
    const auto second = run(service, "chat.send", object({{"text", "and a clap"}}));
    REQUIRE_FALSE(second.ok);
    REQUIRE(second.error.code == ErrorCode::Conflict);
    REQUIRE(api.chat_.sent.size() == 1);

    api.chat_.busy = false;
    const auto blank = run(service, "chat.send", object({{"text", "   "}}));
    REQUIRE_FALSE(blank.ok);
    REQUIRE(blank.error.code == ErrorCode::ValidationFailed);
    const auto empty = run(service, "chat.send", object({{"text", ""}}));
    REQUIRE(empty.error.code == ErrorCode::ValidationFailed);
    const auto nothing = run(service, "chat.send", emptyInput());
    REQUIRE(nothing.error.code == ErrorCode::ValidationFailed);

    api.chat_.refusal = "the console is closing";
    const auto refused = run(service, "chat.send", object({{"text", "hello"}}));
    REQUIRE_FALSE(refused.ok);
    REQUIRE(refused.error.code == ErrorCode::Conflict);
    REQUIRE(refused.error.message.contains("closing"));

    api.chat_.refusal.clear();
    api.chat_.available = false;
    const auto none = run(service, "chat.send", object({{"text", "hello"}}));
    REQUIRE_FALSE(none.ok);
    REQUIRE(none.error.code == ErrorCode::Conflict);
    REQUIRE(api.chat_.sent.size() == 1);
}

TEST_CASE("chat.cancel stops a running request and chat.clear empties the log", "[remote][chat]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    // Nothing runs: nothing to stop.
    const auto idle = run(service, "chat.cancel", emptyInput());
    REQUIRE(idle.ok);
    REQUIRE(matchesSchema(idle, "chat.cancel"));
    REQUIRE(api.chat_.cancels == 0);

    REQUIRE(run(service, "chat.send", object({{"text", "a pad"}})).ok);
    const auto stopped = run(service, "chat.cancel", emptyInput());
    REQUIRE(stopped.ok);
    REQUIRE(api.chat_.cancels == 1);
    REQUIRE_FALSE(static_cast<bool>(stopped.result["busy"]));
    REQUIRE(count(stopped, "blocks") == 3);

    const auto cleared = run(service, "chat.clear", emptyInput());
    REQUIRE(cleared.ok);
    REQUIRE(matchesSchema(cleared, "chat.clear"));
    REQUIRE(api.chat_.clears == 1);
    REQUIRE(count(cleared, "blocks") == 0);

    api.chat_.available = false;
    REQUIRE(run(service, "chat.cancel", emptyInput()).error.code == ErrorCode::Conflict);
    REQUIRE(run(service, "chat.clear", emptyInput()).error.code == ErrorCode::Conflict);
    REQUIRE(api.chat_.clears == 1);
}

TEST_CASE("chat.listCommands names the console's slash commands", "[remote][chat]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto commands = run(service, "chat.listCommands", emptyInput());
    REQUIRE(commands.ok);
    REQUIRE(matchesSchema(commands, "chat.listCommands"));
    REQUIRE(count(commands, "commands") == 2);
    REQUIRE(commands.result["commands"][0]["name"].toString() == "theme");
    REQUIRE(commands.result["commands"][0]["usage"].toString() == "/theme <description>");
}

TEST_CASE("ai.getSettings says which model answers and never a key", "[remote][chat]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto settings = run(service, "ai.getSettings", emptyInput());
    REQUIRE(settings.ok);
    REQUIRE(matchesSchema(settings, "ai.getSettings"));
    REQUIRE(settings.result["preset"].toString() == "local_embedded");
    REQUIRE(count(settings, "presets") == 3);
    REQUIRE(count(settings, "providers") == 2);
    REQUIRE(count(settings, "agents") == 2);
    REQUIRE_FALSE(static_cast<bool>(settings.result["providers"][1]["hasKey"]));
    REQUIRE(settings.result["localServer"]["url"].toString() == "http://localhost:11434/v1");
    REQUIRE_FALSE(static_cast<bool>(settings.result["embeddedModel"]["loaded"]));

    // A key goes in; what comes back says only that one is there.
    const auto keyed = run(service, "ai.updateSettings",
                           object({{"keys", list({object({{"provider", "anthropic"},
                                                          {"key", " sk-test-secret-123 "}})})},
                                   {"localServer", object({{"key", "server-secret-456"}})}}));
    REQUIRE(keyed.ok);
    REQUIRE(matchesSchema(keyed, "ai.updateSettings"));
    REQUIRE(api.chat_.patches.size() == 1);
    REQUIRE(api.chat_.patches[0].keys.size() == 1);
    REQUIRE(api.chat_.patches[0].keys[0].first == "anthropic");
    REQUIRE(api.chat_.patches[0].keys[0].second == "sk-test-secret-123");
    REQUIRE(api.chat_.patches[0].localServerKey == std::optional<std::string>("server-secret-456"));
    REQUIRE_FALSE(api.chat_.patches[0].localServerUrl.has_value());
    REQUIRE(static_cast<bool>(keyed.result["providers"][1]["hasKey"]));
    REQUIRE(static_cast<bool>(keyed.result["localServer"]["hasKey"]));
    const auto wire = juce::JSON::toString(keyed.result);
    REQUIRE_FALSE(wire.contains("secret"));
    REQUIRE_FALSE(juce::JSON::toString(run(service, "ai.getSettings", emptyInput()).result)
                      .contains("secret"));

    // An empty key forgets the stored one.
    const auto forgotten = run(service, "ai.updateSettings",
                               object({{"keys", list({object({{"provider", "anthropic"},
                                                              {"key", ""}})})}}));
    REQUIRE(forgotten.ok);
    REQUIRE_FALSE(static_cast<bool>(forgotten.result["providers"][1]["hasKey"]));

    api.chat_.settings.reset();
    const auto none = run(service, "ai.getSettings", emptyInput());
    REQUIRE_FALSE(none.ok);
    REQUIRE(none.error.code == ErrorCode::Conflict);
    REQUIRE(run(service, "ai.updateSettings", object({{"toolLoop", true}})).error.code ==
            ErrorCode::Conflict);
}

TEST_CASE("ai.updateSettings takes a preset or agents, and passes on what is wrong",
          "[remote][chat]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto preset = run(service, "ai.updateSettings", object({{"preset", "cloud_anthropic"}}));
    REQUIRE(preset.ok);
    REQUIRE(preset.result["preset"].toString() == "cloud_anthropic");

    const auto agents =
        run(service, "ai.updateSettings",
            object({{"agents", list({object({{"role", "music"},
                                             {"provider", "anthropic"},
                                             {"model", " claude-opus-5 "}}),
                                     object({{"role", "command"}, {"provider", "llama_local"}})})},
                    {"toolLoop", true},
                    {"localServer", object({{"url", "http://127.0.0.1:1234/v1"},
                                            {"model", "qwen"}})}}));
    REQUIRE(agents.ok);
    REQUIRE(agents.result["preset"].toString() == "advanced");
    REQUIRE(api.chat_.patches.back().agents.size() == 2);
    REQUIRE(api.chat_.patches.back().agents[0].model == "claude-opus-5");
    REQUIRE(api.chat_.patches.back().agents[1].model.empty());
    REQUIRE(static_cast<bool>(agents.result["toolLoop"]));
    REQUIRE(agents.result["localServer"]["model"].toString() == "qwen");

    const auto patchesBefore = api.chat_.patches.size();
    const auto both = run(service, "ai.updateSettings",
                          object({{"preset", "cloud_anthropic"},
                                  {"agents", list({object({{"role", "music"},
                                                           {"provider", "anthropic"},
                                                           {"model", "x"}})})}}));
    REQUIRE_FALSE(both.ok);
    REQUIRE(both.error.code == ErrorCode::ValidationFailed);
    REQUIRE(api.chat_.patches.size() == patchesBefore);

    api.chat_.settingsProblem = "unknown preset: nope";
    const auto unknown = run(service, "ai.updateSettings", object({{"preset", "nope"}}));
    REQUIRE_FALSE(unknown.ok);
    REQUIRE(unknown.error.code == ErrorCode::ValidationFailed);
    REQUIRE(unknown.error.message.contains("nope"));

    // What the schema does not know is refused before the console is asked.
    api.chat_.settingsProblem.clear();
    const auto extra = run(service, "ai.updateSettings", object({{"apiKey", "x"}}));
    REQUIRE(extra.error.code == ErrorCode::ValidationFailed);
    REQUIRE(api.chat_.patches.size() == patchesBefore);
}

TEST_CASE("ai.setEmbeddedModelLoaded starts a load and lets a model go", "[remote][chat]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    // Nothing in memory: nothing to let go.
    const auto idle = run(service, "ai.setEmbeddedModelLoaded", object({{"loaded", false}}));
    REQUIRE(idle.ok);
    REQUIRE(matchesSchema(idle, "ai.setEmbeddedModelLoaded"));

    const auto loading = run(service, "ai.setEmbeddedModelLoaded", object({{"loaded", true}}));
    REQUIRE(loading.ok);
    REQUIRE(static_cast<bool>(loading.result["embeddedModel"]["loading"]));

    api.chat_.settings->embeddedModelLoading = false;
    api.chat_.loadProblem = "no model file is set (embeddedModelPath)";
    const auto noFile = run(service, "ai.setEmbeddedModelLoaded", object({{"loaded", true}}));
    REQUIRE_FALSE(noFile.ok);
    REQUIRE(noFile.error.code == ErrorCode::Conflict);

    REQUIRE(run(service, "ai.setEmbeddedModelLoaded", emptyInput()).error.code ==
            ErrorCode::ValidationFailed);
}

TEST_CASE("a Hybrid preset names the cloud preset it is made from", "[remote][chat]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto read = run(service, "ai.getSettings", emptyInput());
    REQUIRE(read.ok);
    REQUIRE(matchesSchema(read, "ai.getSettings"));
    REQUIRE_FALSE(static_cast<bool>(read.result["presets"][0]["hybrid"]));
    REQUIRE(static_cast<bool>(read.result["presets"][2]["hybrid"]));
    REQUIRE(read.result["cloudPreset"].toString().isEmpty());

    const auto changed =
        run(service, "ai.updateSettings",
            object({{"preset", "hybrid_speed"}, {"cloudPreset", "cloud_anthropic"}}));
    REQUIRE(changed.ok);
    REQUIRE(matchesSchema(changed, "ai.updateSettings"));
    REQUIRE(changed.result["preset"].toString() == "hybrid_speed");
    REQUIRE(changed.result["cloudPreset"].toString() == "cloud_anthropic");
    REQUIRE(api.chat_.patches.back().cloudPreset == "cloud_anthropic");
}

TEST_CASE("ai.testProvider and ai.probeLocalServer start a question and say how it went",
          "[remote][chat]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto idle = run(service, "ai.getSettings", emptyInput());
    REQUIRE(idle.result["providers"][1]["test"]["state"].toString() == "idle");
    REQUIRE(idle.result["localServer"]["probe"]["state"].toString() == "idle");
    REQUIRE(idle.result["localServer"]["models"].getArray()->isEmpty());

    // The stored key, or one that is being tried before it is stored.
    const auto testing = run(service, "ai.testProvider", object({{"provider", "anthropic"}}));
    REQUIRE(testing.ok);
    REQUIRE(matchesSchema(testing, "ai.testProvider"));
    REQUIRE(testing.result["providers"][1]["test"]["state"].toString() == "running");
    REQUIRE(testing.result["providers"][0]["test"]["state"].toString() == "idle");
    REQUIRE(run(service, "ai.testProvider",
                object({{"provider", "openai_chat"}, {"key", " sk-try "}}))
                .ok);
    REQUIRE(api.chat_.tested.size() == 2);
    REQUIRE_FALSE(api.chat_.tested[0].second.has_value());
    REQUIRE(api.chat_.tested[1].second == "sk-try");
    // The answer never carries a key back.
    REQUIRE_FALSE(juce::JSON::toString(testing.result).contains("sk-"));

    REQUIRE(run(service, "ai.testProvider", object({{"provider", "nobody"}})).error.code ==
            ErrorCode::NotFound);
    REQUIRE(run(service, "ai.testProvider", emptyInput()).error.code ==
            ErrorCode::ValidationFailed);

    api.chat_.settings->providers[1].test = {"ok", "answered in 0.8 s"};
    const auto done = run(service, "ai.getSettings", emptyInput());
    REQUIRE(done.result["providers"][1]["test"]["state"].toString() == "ok");
    REQUIRE(done.result["providers"][1]["test"]["message"].toString() == "answered in 0.8 s");

    const auto asking = run(service, "ai.probeLocalServer", emptyInput());
    REQUIRE(asking.ok);
    REQUIRE(matchesSchema(asking, "ai.probeLocalServer"));
    REQUIRE(asking.result["localServer"]["probe"]["state"].toString() == "running");
    REQUIRE(run(service, "ai.probeLocalServer", object({{"url", "http://localhost:1234/v1"}})).ok);
    REQUIRE(api.chat_.probed.size() == 2);
    REQUIRE_FALSE(api.chat_.probed[0].has_value());
    REQUIRE(api.chat_.probed[1] == "http://localhost:1234/v1");

    api.chat_.settings->localServerProbe = {"ok", "2 models"};
    api.chat_.settings->localServerModels = {"qwen3:8b", "llama3.3"};
    const auto answered = run(service, "ai.getSettings", emptyInput());
    REQUIRE(matchesSchema(answered, "ai.getSettings"));
    REQUIRE(answered.result["localServer"]["models"][1].toString() == "llama3.3");

    // What is wrong with the request is passed on.
    api.chat_.probeProblem = "the provider anthropic has no key to test";
    const auto refused = run(service, "ai.testProvider", object({{"provider", "anthropic"}}));
    REQUIRE(refused.error.code == ErrorCode::ValidationFailed);
    REQUIRE(refused.error.message.contains("no key"));
    REQUIRE(run(service, "ai.probeLocalServer", emptyInput()).error.code ==
            ErrorCode::ValidationFailed);

    api.chat_.settings.reset();
    REQUIRE(run(service, "ai.testProvider", object({{"provider", "anthropic"}})).error.code ==
            ErrorCode::Conflict);
    REQUIRE(run(service, "ai.probeLocalServer", emptyInput()).error.code == ErrorCode::Conflict);
}

TEST_CASE("talking to the console needs edit, its settings need settings", "[remote][chat]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    RequestContext reader;
    reader.scopes = ScopeSet{Scope::Read};
    for (const auto* operation : {"chat.get", "chat.listCommands", "ai.getSettings"})
        REQUIRE(run(service, operation, emptyInput(), reader).ok);
    REQUIRE(run(service, "chat.send", object({{"text", "hi"}}), reader).error.code ==
            ErrorCode::PermissionDenied);
    REQUIRE(run(service, "chat.cancel", emptyInput(), reader).error.code ==
            ErrorCode::PermissionDenied);
    REQUIRE(run(service, "chat.clear", emptyInput(), reader).error.code ==
            ErrorCode::PermissionDenied);
    REQUIRE(api.chat_.sent.empty());

    // An answer may rewrite the project, so sending is an edit; the keys are settings.
    RequestContext editor;
    editor.scopes = ScopeSet{Scope::Read, Scope::Edit};
    REQUIRE(run(service, "chat.send", object({{"text", "hi"}}), editor).ok);
    REQUIRE(run(service, "ai.updateSettings", object({{"toolLoop", true}}), editor).error.code ==
            ErrorCode::PermissionDenied);
    REQUIRE(run(service, "ai.setEmbeddedModelLoaded", object({{"loaded", true}}), editor)
                .error.code == ErrorCode::PermissionDenied);
    REQUIRE(run(service, "ai.testProvider", object({{"provider", "anthropic"}}), editor)
                .error.code == ErrorCode::PermissionDenied);
    REQUIRE(run(service, "ai.probeLocalServer", emptyInput(), editor).error.code ==
            ErrorCode::PermissionDenied);
    REQUIRE(api.chat_.patches.empty());
    REQUIRE(api.chat_.tested.empty());
    REQUIRE(api.chat_.probed.empty());

    RequestContext settings;
    settings.scopes = ScopeSet{Scope::Read, Scope::Settings};
    REQUIRE(run(service, "ai.updateSettings", object({{"toolLoop", true}}), settings).ok);
    REQUIRE(run(service, "chat.clear", emptyInput(), settings).error.code ==
            ErrorCode::PermissionDenied);
}
