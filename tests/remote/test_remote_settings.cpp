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

/// A path that is absolute on whatever this runs on.
juce::String pathOf(const char* name) {
    return juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile(name)
        .getFullPathName();
}

/// Two backends: WASAPI with separate interfaces each way, ASIO with one for both.
void giveAudio(MockMagdaApi& api) {
    auto& settings = api.settings_;
    settings.interfaces = {{"Windows Audio", "Speakers", 0, 2},
                           {"Windows Audio", "Monitors", 0, 6},
                           {"Windows Audio", "Microphone", 2, 0},
                           {"ASIO", "Interface 18i20", 18, 20},
                           {"ASIO", "ASIO4ALL", 2, 2}};
    settings.singleInterfaceBackends = {"ASIO"};
    settings.device.available = true;
    settings.device.backends = {"Windows Audio", "ASIO"};
    settings.device.chosen = AudioIOSettings{.backend = "Windows Audio",
                                             .inputInterface = "Microphone",
                                             .outputInterface = "Monitors",
                                             .sampleRate = 48000.0,
                                             .bufferSize = 480,
                                             .inputChannels = {0, 1},
                                             .outputChannels = {0, 1, 4, 5},
                                             .inputMonoChannels = {0, 1},
                                             .outputMonoChannels = {}};
    settings.device.open = true;
    settings.device.openInterface = "Monitors";
    settings.device.openSampleRate = 48000.0;
    settings.device.openBufferSize = 480;
    settings.device.sampleRates = {44100.0, 48000.0};
    settings.device.bufferSizes = {240, 480, 960};
}

}  // namespace

TEST_CASE("audioDevice.get shows the choice and what it may become", "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    // No engine: the answer still has its shape, and says so.
    const auto none = run(service, "audioDevice.get", emptyInput());
    REQUIRE(none.ok);
    REQUIRE_FALSE(static_cast<bool>(none.result["available"]));
    REQUIRE(matchesSchema(none, "audioDevice.get"));

    giveAudio(api);
    const auto got = run(service, "audioDevice.get", emptyInput());
    REQUIRE(got.ok);
    REQUIRE(matchesSchema(got, "audioDevice.get"));
    REQUIRE(got.result["backend"].toString() == "Windows Audio");
    REQUIRE_FALSE(static_cast<bool>(got.result["singleInterface"]));
    REQUIRE(got.result["outputInterfaces"].getArray()->size() == 2);
    REQUIRE(got.result["inputInterfaces"].getArray()->size() == 1);

    const auto& outputs = *got.result["outputChannels"].getArray();
    REQUIRE(outputs.size() == 6);
    REQUIRE(outputs[0]["name"].toString() == "Out 1");
    REQUIRE(static_cast<bool>(outputs[0]["enabled"]));
    REQUIRE_FALSE(static_cast<bool>(outputs[2]["enabled"]));
    REQUIRE(static_cast<bool>(outputs[5]["enabled"]));
    const auto& inputs = *got.result["inputChannels"].getArray();
    REQUIRE(static_cast<bool>(inputs[1]["mono"]));
    REQUIRE(got.revision == INITIAL_REVISION);
}

TEST_CASE("audioDevice.set changes only what it is given", "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    giveAudio(api);
    const auto before = api.settings_.device.chosen;

    const auto set = run(service, "audioDevice.set", object({{"bufferSize", 240}}));
    REQUIRE(set.ok);
    REQUIRE(matchesSchema(set, "audioDevice.set"));
    REQUIRE(api.settings_.applied.size() == 1);
    auto expected = before;
    expected.bufferSize = 240;
    REQUIRE(api.settings_.applied[0] == expected);
    REQUIRE(static_cast<int>(set.result["bufferSize"]) == 240);

    // The machine's settings are not the project: no undo step and no revision.
    REQUIRE(set.revision == INITIAL_REVISION);
    REQUIRE(api.undo_.compoundDescriptions.empty());

    // Asking for what is already chosen reopens nothing.
    const auto same = run(service, "audioDevice.set", object({{"bufferSize", 240}}));
    REQUIRE(same.ok);
    REQUIRE(api.settings_.applied.size() == 1);
}

TEST_CASE("audioDevice.set keeps the channels a new interface has", "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    giveAudio(api);

    // Six outputs to two: 4 and 5 are gone, 0 and 1 stay.
    const auto set =
        run(service, "audioDevice.set", object({{"outputInterface", "Speakers"}}));
    REQUIRE(set.ok);
    REQUIRE(api.settings_.device.chosen.outputInterface == "Speakers");
    REQUIRE(api.settings_.device.chosen.outputChannels == std::vector<int>{0, 1});
    REQUIRE(api.settings_.device.chosen.inputInterface == "Microphone");
    REQUIRE(api.settings_.device.chosen.inputChannels == std::vector<int>{0, 1});

    // No input at all is a choice, and takes its channels with it.
    const auto noInput = run(service, "audioDevice.set", object({{"inputInterface", ""}}));
    REQUIRE(noInput.ok);
    REQUIRE(api.settings_.device.chosen.inputInterface.empty());
    REQUIRE(api.settings_.device.chosen.inputChannels.empty());
    REQUIRE(api.settings_.device.chosen.inputMonoChannels.empty());

    const auto unknown =
        run(service, "audioDevice.set", object({{"outputInterface", "Headphones"}}));
    REQUIRE_FALSE(unknown.ok);
    REQUIRE(unknown.error.code == ErrorCode::ValidationFailed);
}

TEST_CASE("audioDevice.set opens a new backend on its own defaults", "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    giveAudio(api);

    const auto set = run(service, "audioDevice.set", object({{"backend", "ASIO"}}));
    REQUIRE(set.ok);
    const auto& chosen = api.settings_.device.chosen;
    REQUIRE(chosen.backend == "ASIO");
    REQUIRE(chosen.outputInterface == "Interface 18i20");
    REQUIRE(chosen.inputInterface == "Interface 18i20");
    // Nothing is opened because the interface advertises it.
    REQUIRE(chosen.inputChannels.empty());
    REQUIRE(chosen.inputMonoChannels.empty());
    REQUIRE(chosen.outputChannels == std::vector<int>{0, 1});
    REQUIRE(static_cast<bool>(set.result["singleInterface"]));

    // One interface for both directions: naming either names both.
    const auto other =
        run(service, "audioDevice.set", object({{"outputInterface", "ASIO4ALL"}}));
    REQUIRE(other.ok);
    REQUIRE(chosen.inputInterface == "ASIO4ALL");
    REQUIRE(chosen.outputInterface == "ASIO4ALL");

    const auto split = run(service, "audioDevice.set",
                           object({{"inputInterface", "ASIO4ALL"},
                                   {"outputInterface", "Interface 18i20"}}));
    REQUIRE_FALSE(split.ok);
    REQUIRE(split.error.code == ErrorCode::ValidationFailed);

    const auto unknown = run(service, "audioDevice.set", object({{"backend", "JACK"}}));
    REQUIRE_FALSE(unknown.ok);
    REQUIRE(unknown.error.code == ErrorCode::ValidationFailed);
}

TEST_CASE("audioDevice.set takes channels the interface has", "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    giveAudio(api);

    const auto set = run(service, "audioDevice.set",
                         object({{"outputChannels", list({3, 2, 2})},
                                 {"inputChannels", list({0})},
                                 {"previewOutputChannel", 2}}));
    REQUIRE(set.ok);
    const auto& chosen = api.settings_.device.chosen;
    REQUIRE(chosen.outputChannels == std::vector<int>{2, 3});
    REQUIRE(chosen.inputChannels == std::vector<int>{0});
    // A channel that is no longer enabled is no longer a mono one.
    REQUIRE(chosen.inputMonoChannels == std::vector<int>{0});
    REQUIRE(static_cast<int>(set.result["previewOutputChannel"]) == 2);

    const auto beyond =
        run(service, "audioDevice.set", object({{"outputChannels", list({0, 6})}}));
    REQUIRE_FALSE(beyond.ok);
    REQUIRE(beyond.error.code == ErrorCode::ValidationFailed);

    const auto monoNotEnabled =
        run(service, "audioDevice.set", object({{"outputMonoChannels", list({0})}}));
    REQUIRE_FALSE(monoNotEnabled.ok);
    REQUIRE(monoNotEnabled.error.code == ErrorCode::ValidationFailed);

    const auto oddPreview =
        run(service, "audioDevice.set", object({{"previewOutputChannel", 1}}));
    REQUIRE_FALSE(oddPreview.ok);
    REQUIRE(oddPreview.error.code == ErrorCode::ValidationFailed);
    REQUIRE(api.settings_.applied.size() == 1);
}

TEST_CASE("audioDevice.set reopens the previous choice when the new one is refused",
          "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    giveAudio(api);
    const auto before = api.settings_.device.chosen;
    auto asked = before;
    asked.sampleRate = 44100.0;
    api.settings_.refused = asked;

    const auto set = run(service, "audioDevice.set", object({{"sampleRate", 44100.0}}));
    REQUIRE_FALSE(set.ok);
    REQUIRE(set.error.code == ErrorCode::Conflict);
    REQUIRE(set.error.message.contains("device refused"));
    REQUIRE(api.settings_.applied.size() == 2);
    REQUIRE(api.settings_.applied[1] == before);
    REQUIRE(api.settings_.device.chosen == before);
    REQUIRE(api.settings_.device.open);
}

TEST_CASE("audioDevice.openControlPanel needs a driver that has one", "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    giveAudio(api);

    const auto none = run(service, "audioDevice.openControlPanel", emptyInput());
    REQUIRE_FALSE(none.ok);
    REQUIRE(none.error.code == ErrorCode::Conflict);

    api.settings_.device.hasControlPanel = true;
    const auto opened = run(service, "audioDevice.openControlPanel", emptyInput());
    REQUIRE(opened.ok);
    REQUIRE(api.settings_.controlPanelsOpened == 1);
}

TEST_CASE("audioDevice.setChannelName names a channel or a pair of the chosen interface",
          "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto noEngine = run(service, "audioDevice.setChannelName",
                              object({{"direction", "input"}, {"channel", 0}, {"name", "Mic"}}));
    REQUIRE_FALSE(noEngine.ok);
    REQUIRE(noEngine.error.code == ErrorCode::Conflict);

    giveAudio(api);
    const auto mono = run(service, "audioDevice.setChannelName",
                          object({{"direction", "input"}, {"channel", 1}, {"name", "  Vocal  "}}));
    REQUIRE(mono.ok);
    REQUIRE(matchesSchema(mono, "audioDevice.setChannelName"));
    REQUIRE((*mono.result["inputChannels"].getArray())[1]["userName"].toString() == "Vocal");
    REQUIRE((*mono.result["inputChannels"].getArray())[0]["userName"].toString().isEmpty());
    // The machine's, not the project's: no revision.
    REQUIRE(mono.revision == INITIAL_REVISION);

    // A pair is named apart from its two channels.
    const auto pair = run(service, "audioDevice.setChannelName",
                          object({{"direction", "output"},
                                  {"channel", 4},
                                  {"pair", true},
                                  {"name", "Headphones"}}));
    REQUIRE(pair.ok);
    const auto& outputs = *pair.result["outputChannels"].getArray();
    REQUIRE(outputs[4]["pairName"].toString() == "Headphones");
    REQUIRE(outputs[4]["userName"].toString().isEmpty());
    REQUIRE(outputs[5]["pairName"].toString().isEmpty());

    const auto same = run(service, "audioDevice.setChannelName",
                          object({{"direction", "input"}, {"channel", 1}, {"name", "Vocal"}}));
    REQUIRE(same.ok);
    REQUIRE((*same.result["inputChannels"].getArray())[1]["userName"].toString() == "Vocal");

    const auto cleared = run(service, "audioDevice.setChannelName",
                             object({{"direction", "input"}, {"channel", 1}, {"name", ""}}));
    REQUIRE(cleared.ok);
    REQUIRE((*cleared.result["inputChannels"].getArray())[1]["userName"].toString().isEmpty());

    // The microphone has two channels; the monitors' last pair starts on 4.
    for (const auto& input :
         {object({{"direction", "input"}, {"channel", 2}, {"name", "x"}}),
          object({{"direction", "input"}, {"channel", 1}, {"pair", true}, {"name", "x"}}),
          object({{"direction", "output"}, {"channel", 5}, {"pair", true}, {"name", "x"}})}) {
        const auto refused = run(service, "audioDevice.setChannelName", input);
        REQUIRE_FALSE(refused.ok);
        REQUIRE(refused.error.code == ErrorCode::ValidationFailed);
    }

    api.settings_.device.chosen.inputInterface.clear();
    const auto noInput = run(service, "audioDevice.setChannelName",
                             object({{"direction", "input"}, {"channel", 0}, {"name", "x"}}));
    REQUIRE_FALSE(noInput.ok);
    REQUIRE(noInput.error.code == ErrorCode::Conflict);
}

TEST_CASE("midiPorts turn inputs on and off and choose the default output",
          "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    api.settings_.ports.inputs = {{"in-1", "Keyboard", true}, {"in-2", "Pads", false}};
    api.settings_.ports.outputs = {{"out-1", "Synth", false}};

    const auto got = run(service, "midiPorts.get", emptyInput());
    REQUIRE(got.ok);
    REQUIRE(matchesSchema(got, "midiPorts.get"));
    REQUIRE(got.result["inputs"].getArray()->size() == 2);
    REQUIRE(got.result["defaultOutput"].toString().isEmpty());

    const auto off = run(service, "midiPorts.setInputEnabled",
                         object({{"id", "in-1"}, {"enabled", false}}));
    REQUIRE(off.ok);
    REQUIRE(matchesSchema(off, "midiPorts.setInputEnabled"));
    REQUIRE_FALSE(api.settings_.ports.inputs[0].enabled);
    REQUIRE_FALSE(static_cast<bool>((*off.result["inputs"].getArray())[0]["enabled"]));
    REQUIRE(off.revision == INITIAL_REVISION);

    const auto missing = run(service, "midiPorts.setInputEnabled",
                             object({{"id", "in-9"}, {"enabled", true}}));
    REQUIRE_FALSE(missing.ok);
    REQUIRE(missing.error.code == ErrorCode::NotFound);

    const auto chosen = run(service, "midiPorts.setDefaultOutput", object({{"id", "out-1"}}));
    REQUIRE(chosen.ok);
    REQUIRE(api.settings_.ports.defaultOutput == "out-1");

    const auto unknown = run(service, "midiPorts.setDefaultOutput", object({{"id", "out-9"}}));
    REQUIRE_FALSE(unknown.ok);
    REQUIRE(unknown.error.code == ErrorCode::NotFound);

    const auto none = run(service, "midiPorts.setDefaultOutput", object({{"id", ""}}));
    REQUIRE(none.ok);
    REQUIRE(api.settings_.ports.defaultOutput.isEmpty());

    // A port another program holds does not open: that is said, not passed off as chosen.
    api.settings_.busyOutput = "out-1";
    const auto busy = run(service, "midiPorts.setDefaultOutput", object({{"id", "out-1"}}));
    REQUIRE_FALSE(busy.ok);
    REQUIRE(busy.error.code == ErrorCode::Conflict);
    REQUIRE(api.settings_.ports.defaultOutput.isEmpty());
}

TEST_CASE("pluginScan starts one scan at a time and can stop it", "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    // No plug-in list attached: there is nothing to scan into.
    const auto nothing = run(service, "pluginScan.start", object({{"mode", "new"}}));
    REQUIRE_FALSE(nothing.ok);
    REQUIRE(nothing.error.code == ErrorCode::Conflict);

    api.settings_.scan.available = true;
    api.settings_.scan.pluginCount = 12;
    api.settings_.scan.excluded = {{pathOf("Broken.vst3"), "crash", "2026-12-01"}};

    const auto idle = run(service, "pluginScan.get", emptyInput());
    REQUIRE(idle.ok);
    REQUIRE(matchesSchema(idle, "pluginScan.get"));
    REQUIRE(idle.result["mode"].isVoid());
    REQUIRE(idle.result["last"].isVoid());
    REQUIRE((*idle.result["excluded"].getArray())[0]["name"].toString() == "Broken.vst3");

    const auto started = run(service, "pluginScan.start", object({{"mode", "new"}}));
    REQUIRE(started.ok);
    REQUIRE(matchesSchema(started, "pluginScan.start"));
    REQUIRE(static_cast<bool>(started.result["scanning"]));
    REQUIRE(started.result["mode"].toString() == "new");
    REQUIRE(started.revision == INITIAL_REVISION);

    const auto second = run(service, "pluginScan.start", object({{"mode", "all"}}));
    REQUIRE_FALSE(second.ok);
    REQUIRE(second.error.code == ErrorCode::Conflict);

    // What is left out is what the scanner reads as it goes.
    const auto midScan =
        run(service, "pluginScan.setOptions", object({{"excluded", list({})}}));
    REQUIRE_FALSE(midScan.ok);
    REQUIRE(midScan.error.code == ErrorCode::Conflict);

    const auto stopped = run(service, "pluginScan.cancel", emptyInput());
    REQUIRE(stopped.ok);
    REQUIRE_FALSE(static_cast<bool>(stopped.result["scanning"]));

    api.settings_.scan.last = PluginScanOutcome{.newOnly = true,
                                                .success = true,
                                                .cancelled = false,
                                                .added = 2,
                                                .total = 14,
                                                .failed = {pathOf("Odd.vst3")}};
    const auto after = run(service, "pluginScan.get", emptyInput());
    REQUIRE(matchesSchema(after, "pluginScan.get"));
    REQUIRE(static_cast<int>(after.result["last"]["added"]) == 2);
}

TEST_CASE("pluginScan.setOptions changes only what it is given", "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    api.settings_.scan.available = true;
    api.settings_.scan.scanOnStartup = true;
    api.settings_.scan.excluded = {{pathOf("Broken.vst3"), "crash", "2026-12-01"}};
    const auto plugins = pathOf("Plugins");
    const auto more = pathOf("More");

    const auto paths =
        run(service, "pluginScan.setOptions",
            object({{"customPaths", list({plugins, " " + plugins + " ", more})}}));
    REQUIRE(paths.ok);
    REQUIRE(matchesSchema(paths, "pluginScan.setOptions"));
    REQUIRE(api.settings_.scan.customPaths ==
            std::vector<std::string>{plugins.toStdString(), more.toStdString()});
    // Left alone: nothing else was named.
    REQUIRE(api.settings_.scan.scanOnStartup);
    REQUIRE(api.settings_.scan.excluded.size() == 1);
    REQUIRE_FALSE(api.settings_.optionsSet[0].excludedPaths.has_value());

    const auto relative =
        run(service, "pluginScan.setOptions", object({{"customPaths", list({"Plugins"})}}));
    REQUIRE_FALSE(relative.ok);
    REQUIRE(relative.error.code == ErrorCode::ValidationFailed);

    const auto cleared = run(service, "pluginScan.setOptions",
                             object({{"scanOnStartup", false}, {"excluded", list({})}}));
    REQUIRE(cleared.ok);
    REQUIRE_FALSE(api.settings_.scan.scanOnStartup);
    REQUIRE(api.settings_.scan.excluded.empty());
    REQUIRE(cleared.revision == INITIAL_REVISION);
}

TEST_CASE("models are listed, fetched, stopped and removed", "[remote][settings]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    auto& settings = api.settings_;

    const auto none = run(service, "models.list", emptyInput());
    REQUIRE(none.ok);
    REQUIRE(matchesSchema(none, "models.list"));
    REQUIRE(none.result["models"].getArray()->isEmpty());

    ModelView tagger;
    tagger.id = "sample-tagger";
    tagger.name = "Sample tagger";
    tagger.purpose = "media";
    tagger.sizeBytes = 622000000;
    tagger.location = "C:/Data/MediaDB/models";
    tagger.source = "https://huggingface.co/ConceptualMachines/magda-sample-tagger";
    ModelView assistant;
    assistant.id = "llm";
    assistant.name = "MAGDA model";
    assistant.purpose = "assistant";
    assistant.sizeBytes = 4683073568;
    assistant.state = "paused";
    assistant.bytesDone = 1200000000;
    assistant.bytesTotal = 4683073568;
    assistant.resumable = true;
    assistant.removable = true;
    assistant.takesFolder = true;
    settings.modelList = {tagger, assistant};

    const auto listed = run(service, "models.list", emptyInput());
    REQUIRE(listed.ok);
    REQUIRE(matchesSchema(listed, "models.list"));
    const auto& first = listed.result["models"][0];
    REQUIRE(first["id"].toString() == "sample-tagger");
    REQUIRE(first["purpose"].toString() == "media");
    REQUIRE(static_cast<juce::int64>(first["sizeBytes"]) == 622000000);
    REQUIRE_FALSE(static_cast<bool>(first["installed"]));
    REQUIRE(first["state"].toString() == "idle");
    // More than four gigabytes come through whole.
    const auto& second = listed.result["models"][1];
    REQUIRE(static_cast<juce::int64>(second["sizeBytes"]) == 4683073568);
    REQUIRE(static_cast<juce::int64>(second["bytesDone"]) == 1200000000);
    REQUIRE(second["state"].toString() == "paused");
    REQUIRE(static_cast<bool>(second["takesFolder"]));

    const auto started = run(service, "models.download", object({{"id", "sample-tagger"}}));
    REQUIRE(started.ok);
    REQUIRE(matchesSchema(started, "models.download"));
    REQUIRE(started.result["models"][0]["state"].toString() == "downloading");
    REQUIRE(run(service, "models.download", object({{"id", "llm"}, {"folder", " D:/Models "}})).ok);
    const auto stopped = run(service, "models.cancel", object({{"id", "sample-tagger"}}));
    REQUIRE(stopped.ok);
    REQUIRE(stopped.result["models"][0]["state"].toString() == "idle");
    REQUIRE(run(service, "models.remove", object({{"id", "llm"}})).ok);
    REQUIRE(settings.modelCalls ==
            juce::StringArray{"download sample-tagger", "download llm into D:/Models",
                              "cancel sample-tagger", "remove llm"});

    REQUIRE(run(service, "models.download", object({{"id", "nothing"}})).error.code ==
            ErrorCode::NotFound);
    REQUIRE(run(service, "models.download", emptyInput()).error.code ==
            ErrorCode::ValidationFailed);

    // What did not happen is said in the client's terms.
    const auto answers = [&](ModelChange::Status status) {
        settings.modelAnswer = ModelChange{status, "why"};
        return run(service, "models.remove", object({{"id", "llm"}}));
    };
    REQUIRE(answers(ModelChange::Status::Busy).error.code == ErrorCode::Conflict);
    REQUIRE(answers(ModelChange::Status::Busy).error.message == "why");
    REQUIRE(answers(ModelChange::Status::Invalid).error.code == ErrorCode::ValidationFailed);
    REQUIRE(answers(ModelChange::Status::Failed).error.code == ErrorCode::InternalError);
    REQUIRE(answers(ModelChange::Status::Unchanged).ok);
}

TEST_CASE("The machine's settings need the settings scope, and edit does not carry it",
          "[remote][settings][permissions]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    giveAudio(api);
    api.settings_.scan.available = true;
    api.settings_.ports.inputs = {{"in-1", "Keyboard", true}};

    struct Case {
        const char* operation;
        juce::var input;
    };
    const std::vector<Case> cases = {
        {"audioDevice.set", object({{"bufferSize", 240}})},
        {"audioDevice.openControlPanel", emptyInput()},
        {"audioDevice.setChannelName",
         object({{"direction", "output"}, {"channel", 0}, {"name", "Mains"}})},
        {"midiPorts.setInputEnabled", object({{"id", "in-1"}, {"enabled", false}})},
        {"midiPorts.setDefaultOutput", object({{"id", ""}})},
        {"pluginScan.start", object({{"mode", "new"}})},
        {"pluginScan.cancel", emptyInput()},
        {"pluginScan.setOptions", object({{"scanOnStartup", true}})},
        {"models.download", object({{"id", "llm"}})},
        {"models.cancel", object({{"id", "llm"}})},
        {"models.remove", object({{"id", "llm"}})},
    };

    RequestContext editor;
    editor.scopes = ScopeSet{Scope::Read, Scope::Edit, Scope::Transport, Scope::Session,
                             Scope::HardwareMidi};
    for (const auto& testCase : cases) {
        const auto refused = run(service, testCase.operation, testCase.input, editor);
        REQUIRE_FALSE(refused.ok);
        REQUIRE(refused.error.code == ErrorCode::PermissionDenied);
        REQUIRE(refused.error.message.contains("settings"));
    }
    REQUIRE(api.settings_.applied.empty());
    REQUIRE_FALSE(api.settings_.scan.scanning);

    // Reading them is what being admitted at all means.
    RequestContext reader;
    reader.scopes = ScopeSet{Scope::Read};
    REQUIRE(api.settings_.modelCalls.isEmpty());
    for (const auto* operation :
         {"audioDevice.get", "midiPorts.get", "pluginScan.get", "models.list"})
        REQUIRE(run(service, operation, emptyInput(), reader).ok);

    RequestContext settings;
    settings.scopes = ScopeSet{Scope::Read, Scope::Settings};
    for (const auto& testCase : cases) {
        const auto allowed = run(service, testCase.operation, testCase.input, settings);
        REQUIRE(allowed.error.code != ErrorCode::PermissionDenied);
    }
}
