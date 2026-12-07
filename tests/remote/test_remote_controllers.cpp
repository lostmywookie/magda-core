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

juce::var tempoTarget() {
    return object({{"kind", "tempo"}});
}

juce::var volumeTarget(TrackId track) {
    return object({{"kind", "track_volume"},
                   {"devicePath", toJson(makeDevicePathDto(ChainNodePath::trackLevel(track)))}});
}

void addTrack(MockMagdaApi& api, TrackId id, const char* name) {
    TrackInfo track;
    track.id = id;
    track.name = name;
    api.tracks_.tracks.push_back(track);
}

BindingView learned(const char* id, const ControlTarget& target, int cc) {
    BindingView binding;
    binding.id = id;
    binding.project = true;
    binding.port = "Keys";
    binding.message = "cc";
    binding.number = cc;
    binding.targetKind = "control";
    binding.target = target;
    binding.mode = "absolute";
    binding.curve = "linear";
    return binding;
}

}  // namespace

TEST_CASE("controllers.list shows the controllers, the profiles and the inputs",
          "[remote][controllers]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    api.controllers_.view.controllers = {
        {"c1", "Launchkey 37", "Novation", "novation.launchkey", "in-1", "Launchkey MIDI", true,
         true, 8}};
    api.controllers_.view.profiles = {{"generic.8_knob", "Generic", "8 knobs", 8}};
    api.controllers_.view.inputs = {{"in-1", "Launchkey MIDI"}, {"in-2", "Keys"}};
    api.controllers_.view.revision = 4;

    const auto listed = run(service, "controllers.list", emptyInput());
    REQUIRE(listed.ok);
    REQUIRE(matchesSchema(listed, "controllers.list"));
    REQUIRE(count(listed, "controllers") == 1);
    REQUIRE(count(listed, "profiles") == 1);
    REQUIRE(count(listed, "inputs") == 2);
    const auto& row = listed.result["controllers"][0];
    REQUIRE(row["name"].toString() == "Launchkey 37");
    REQUIRE(row["inputPortName"].toString() == "Launchkey MIDI");
    REQUIRE(static_cast<bool>(row["enabled"]));
    REQUIRE(static_cast<int>(row["bindingCount"]) == 8);
    REQUIRE(static_cast<int>(listed.result["profiles"][0]["controlCount"]) == 8);
    REQUIRE(static_cast<int>(listed.result["revision"]) == 4);
}

TEST_CASE("controllers.add, update and remove", "[remote][controllers]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto added = run(service, "controllers.add",
                           object({{"profileId", "generic.8_knob"}, {"inputPort", "in-2"}}));
    REQUIRE(added.ok);
    REQUIRE(matchesSchema(added, "controllers.add"));
    REQUIRE(added.result["id"].toString() == "c1");
    REQUIRE(count(added, "controllers") == 1);
    REQUIRE(added.result["controllers"][0]["inputPort"].toString() == "in-2");

    const auto off = run(service, "controllers.update", object({{"id", "c1"}, {"enabled", false}}));
    REQUIRE(off.ok);
    REQUIRE_FALSE(static_cast<bool>(off.result["controllers"][0]["enabled"]));
    const auto noPort =
        run(service, "controllers.update", object({{"id", "c1"}, {"inputPort", ""}}));
    REQUIRE(noPort.ok);
    REQUIRE(noPort.result["controllers"][0]["inputPort"].toString().isEmpty());

    // Nothing to change, a controller that is not there, and what the application refuses.
    REQUIRE(run(service, "controllers.update", object({{"id", "c1"}})).error.code ==
            ErrorCode::ValidationFailed);
    REQUIRE(run(service, "controllers.update", object({{"id", "nope"}, {"enabled", true}}))
                .error.code == ErrorCode::NotFound);
    api.controllers_.problem = "there is no controller profile x";
    const auto refused = run(service, "controllers.add", object({{"profileId", "x"}}));
    REQUIRE(refused.error.code == ErrorCode::NotFound);
    REQUIRE(refused.error.message.contains("there is no controller profile x"));
    api.controllers_.problem = {};

    REQUIRE(run(service, "controllers.remove", object({{"id", "nope"}})).error.code ==
            ErrorCode::NotFound);
    const auto removed = run(service, "controllers.remove", object({{"id", "c1"}}));
    REQUIRE(removed.ok);
    REQUIRE(count(removed, "controllers") == 0);
}

TEST_CASE("bindings.list names what a binding drives", "[remote][controllers]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    addTrack(api, 3, "Bass");

    auto profile = learned("b3", ControlTarget::tempo(), 0);
    profile.project = false;
    profile.port = {};
    profile.controllerId = "c1";
    profile.controllerName = "Launchkey 37";
    profile.targetKind = "resolver";
    profile.targetName = "focused.macro (macroIndex=0)";
    profile.target.reset();  // nothing is focused
    api.controllers_.bound.bindings = {learned("b1", ControlTarget::trackVolume(3), 7),
                                       learned("b2", ControlTarget::tempo(), 21), profile};
    api.controllers_.bound.revision = 9;

    const auto listed = run(service, "bindings.list", emptyInput());
    REQUIRE(listed.ok);
    REQUIRE(matchesSchema(listed, "bindings.list"));
    REQUIRE(count(listed, "bindings") == 3);
    const auto& volume = listed.result["bindings"][0];
    REQUIRE(volume["scope"].toString() == "project");
    REQUIRE(volume["source"]["kind"].toString() == "midi");
    REQUIRE(volume["source"]["port"].toString() == "Keys");
    REQUIRE(static_cast<int>(volume["source"]["number"]) == 7);
    REQUIRE(volume["target"]["kind"].toString() == "track_volume");
    REQUIRE(static_cast<int>(volume["target"]["devicePath"]["trackId"]) == 3);
    REQUIRE(volume["label"].toString() == juce::String::fromUTF8("Bass \xe2\x80\xba Volume"));
    const auto& tempo = listed.result["bindings"][1];
    REQUIRE(tempo["target"]["devicePath"].isVoid());
    REQUIRE(tempo["label"].toString() == "Tempo");
    const auto& knob = listed.result["bindings"][2];
    REQUIRE(knob["scope"].toString() == "global");
    REQUIRE(knob["targetKind"].toString() == "resolver");
    REQUIRE(knob["target"].isVoid());
    REQUIRE(knob["label"].toString().isEmpty());
    REQUIRE(knob["source"]["controllerName"].toString() == "Launchkey 37");
}

TEST_CASE("bindings.remove and bindings.clear", "[remote][controllers]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    addTrack(api, 3, "Bass");
    api.controllers_.bound.bindings = {learned("b1", ControlTarget::trackVolume(3), 7),
                                       learned("b2", ControlTarget::tempo(), 21),
                                       learned("b3", ControlTarget::tempo(), 22)};

    REQUIRE(run(service, "bindings.remove", object({{"id", "nope"}})).error.code ==
            ErrorCode::NotFound);
    const auto removed = run(service, "bindings.remove", object({{"id", "b1"}}));
    REQUIRE(removed.ok);
    REQUIRE(matchesSchema(removed, "bindings.remove"));
    REQUIRE(count(removed, "bindings") == 2);

    const auto cleared = run(service, "bindings.clear", object({{"target", tempoTarget()}}));
    REQUIRE(cleared.ok);
    REQUIRE(matchesSchema(cleared, "bindings.clear"));
    REQUIRE(static_cast<int>(cleared.result["removed"]) == 2);
    REQUIRE(count(cleared, "bindings") == 0);
    // Nothing left to clear: no change.
    const auto again = run(service, "bindings.clear", object({{"target", tempoTarget()}}));
    REQUIRE(again.ok);
    REQUIRE(static_cast<int>(again.result["removed"]) == 0);

    // A target the project does not have, and one that is no target.
    REQUIRE(run(service, "bindings.clear", object({{"target", volumeTarget(99)}})).error.code ==
            ErrorCode::NotFound);
    REQUIRE(run(service, "bindings.clear",
                object({{"target", object({{"kind", "plugin_param"}})}}))
                .error.code == ErrorCode::ValidationFailed);
    REQUIRE(api.controllers_.cleared.size() == 2);
}

TEST_CASE("bindings.update changes the mode, the range and the curve", "[remote][controllers]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    auto rule = learned("b2", ControlTarget::tempo(), 21);
    rule.targetKind = "resolver";
    rule.controllerId = "c1";
    api.controllers_.bound.bindings = {learned("b1", ControlTarget::tempo(), 7), rule};

    const auto updated = run(service, "bindings.update",
                             object({{"id", "b1"},
                                     {"mode", "relative_binoff"},
                                     {"min", 0.25},
                                     {"max", 0.75},
                                     {"curve", "scurve"}}));
    REQUIRE(updated.ok);
    REQUIRE(matchesSchema(updated, "bindings.update"));
    const auto& first = updated.result["bindings"][0];
    CHECK(first["mode"].toString() == "relative_binoff");
    CHECK(static_cast<double>(first["min"]) == 0.25);
    CHECK(static_cast<double>(first["max"]) == 0.75);
    CHECK(first["curve"].toString() == "scurve");

    // One field: the others keep their values. A range the other way round inverts.
    const auto inverted = run(service, "bindings.update", object({{"id", "b1"}, {"max", 0.0}}));
    REQUIRE(inverted.ok);
    CHECK(inverted.result["bindings"][0]["mode"].toString() == "relative_binoff");
    CHECK(static_cast<double>(inverted.result["bindings"][0]["min"]) == 0.25);
    CHECK(static_cast<double>(inverted.result["bindings"][0]["max"]) == 0.0);

    // The same again changes nothing.
    const auto revision = api.controllers_.bound.revision;
    REQUIRE(run(service, "bindings.update", object({{"id", "b1"}, {"max", 0.0}})).ok);
    CHECK(api.controllers_.bound.revision == revision);

    CHECK(run(service, "bindings.update", object({{"id", "b1"}})).error.code ==
          ErrorCode::ValidationFailed);
    CHECK(run(service, "bindings.update", object({{"id", "b1"}, {"mode", "sideways"}}))
              .error.code == ErrorCode::ValidationFailed);
    CHECK(run(service, "bindings.update", object({{"id", "b1"}, {"min", 1.5}})).error.code ==
          ErrorCode::ValidationFailed);
    CHECK(run(service, "bindings.update", object({{"id", "nope"}, {"min", 0.5}})).error.code ==
          ErrorCode::NotFound);
    // A rule a profile brought is the profile's.
    CHECK(run(service, "bindings.update", object({{"id", "b2"}, {"min", 0.5}})).error.code ==
          ErrorCode::Conflict);
    CHECK(api.controllers_.bound.bindings[1].min == 0.0f);
}

TEST_CASE("controllers.importProfile keeps a profile file", "[remote][controllers]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    api.controllers_.view.profilesFolder = "C:/Data/controllers";

    const auto listed = run(service, "controllers.list", emptyInput());
    REQUIRE(listed.ok);
    REQUIRE(matchesSchema(listed, "controllers.list"));
    CHECK(listed.result["profilesFolder"].toString() == "C:/Data/controllers");

    const auto path = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("my-surface.json")
                          .getFullPathName();
    const auto imported = run(service, "controllers.importProfile", object({{"path", path}}));
    REQUIRE(imported.ok);
    REQUIRE(matchesSchema(imported, "controllers.importProfile"));
    CHECK(imported.result["profileId"].toString() == "imported.profile");
    CHECK(count(imported, "profiles") == 1);
    CHECK(api.controllers_.importedFile.getFullPathName() == path);
    CHECK_FALSE(api.controllers_.importedOverwrite);

    CHECK(run(service, "controllers.importProfile", object({{"path", "relative.json"}}))
              .error.code == ErrorCode::ValidationFailed);

    api.controllers_.importAnswer = {ProfileImport::Status::Exists, "imported.profile",
                                     "there is a profile imported.profile already"};
    const auto exists = run(service, "controllers.importProfile", object({{"path", path}}));
    CHECK(exists.error.code == ErrorCode::Conflict);
    api.controllers_.importAnswer = {ProfileImport::Status::Imported, "imported.profile", {}};
    REQUIRE(run(service, "controllers.importProfile",
                object({{"path", path}, {"overwrite", true}}))
                .ok);
    CHECK(api.controllers_.importedOverwrite);

    api.controllers_.importAnswer = {ProfileImport::Status::Invalid, {},
                                     "the profile is not valid: no controls"};
    const auto invalid = run(service, "controllers.importProfile", object({{"path", path}}));
    CHECK(invalid.error.code == ErrorCode::ValidationFailed);
    CHECK(invalid.error.message.contains("no controls"));
    api.controllers_.importAnswer = {ProfileImport::Status::NotFound, {}, "there is no file"};
    CHECK(run(service, "controllers.importProfile", object({{"path", path}})).error.code ==
          ErrorCode::NotFound);
}

TEST_CASE("controllerScripts lists the scripts and passes changes on", "[remote][controllers]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    auto& scripts = api.controllers_.scriptsView;

    // A MAGDA with no script engine says so and refuses the rest.
    const auto none = run(service, "controllerScripts.list", emptyInput());
    REQUIRE(none.ok);
    REQUIRE(matchesSchema(none, "controllerScripts.list"));
    CHECK_FALSE(static_cast<bool>(none.result["available"]));
    api.controllers_.scriptAnswer = {ScriptChange::Status::Unavailable, {}};
    CHECK(run(service, "controllerScripts.reload", emptyInput()).error.code ==
          ErrorCode::Conflict);

    scripts.available = true;
    scripts.scripts = {{"launchkey.lua", true, false, "out-1", ""},
                       {"my-surface.lua", false, false, "", "in-2"}};
    scripts.offered.add("apc.lua");
    scripts.folder = "C:/Data/Scripts/Controllers";
    scripts.error = "my-surface.lua:3: unexpected symbol";
    scripts.inputs = {{"in-2", "Surface"}};
    scripts.outputs = {{"out-1", "Launchkey"}};
    api.controllers_.scriptAnswer = {ScriptChange::Status::Done, {}};

    const auto listed = run(service, "controllerScripts.list", emptyInput());
    REQUIRE(listed.ok);
    REQUIRE(matchesSchema(listed, "controllerScripts.list"));
    REQUIRE(count(listed, "scripts") == 2);
    CHECK(static_cast<bool>(listed.result["scripts"][0]["factory"]));
    CHECK(listed.result["scripts"][0]["midiOutputPort"].toString() == "out-1");
    CHECK(listed.result["scripts"][1]["dawInputPort"].toString() == "in-2");
    CHECK(listed.result["offered"][0].toString() == "apc.lua");
    CHECK(listed.result["error"].toString().contains("unexpected symbol"));
    CHECK(listed.result["outputs"][0]["name"].toString() == "Launchkey");

    const auto activated =
        run(service, "controllerScripts.activate", object({{"name", "my-surface.lua"}}));
    REQUIRE(activated.ok);
    REQUIRE(matchesSchema(activated, "controllerScripts.activate"));
    CHECK(activated.result["active"].toString() == "my-surface.lua");
    CHECK(static_cast<bool>(activated.result["scripts"][1]["active"]));
    REQUIRE(run(service, "controllerScripts.deactivate", emptyInput()).ok);
    REQUIRE(run(service, "controllerScripts.reload", emptyInput()).ok);

    // One port: the other is left as it is. None at all is no request.
    REQUIRE(run(service, "controllerScripts.setPorts",
                object({{"name", "my-surface.lua"}, {"midiOutputPort", "out-1"}}))
                .ok);
    REQUIRE(run(service, "controllerScripts.setPorts",
                object({{"name", "my-surface.lua"}, {"midiOutputPort", ""}, {"dawInputPort", ""}}))
                .ok);
    CHECK(run(service, "controllerScripts.setPorts", object({{"name", "my-surface.lua"}}))
              .error.code == ErrorCode::ValidationFailed);

    const auto path = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("new-surface.lua")
                          .getFullPathName();
    REQUIRE(run(service, "controllerScripts.import", object({{"path", path}})).ok);
    REQUIRE(run(service, "controllerScripts.import",
                object({{"path", path}, {"overwrite", true}}))
                .ok);
    CHECK(run(service, "controllerScripts.import", object({{"path", "new-surface.lua"}}))
              .error.code == ErrorCode::ValidationFailed);
    REQUIRE(run(service, "controllerScripts.setFactoryEnabled",
                object({{"name", "apc.lua"}, {"enabled", true}}))
                .ok);
    REQUIRE(run(service, "controllerScripts.remove", object({{"name", "my-surface.lua"}})).ok);
    CHECK(api.controllers_.scriptCalls ==
          juce::StringArray{"reload", "activate my-surface.lua", "deactivate", "reload",
                            "ports my-surface.lua out=out-1 in=(kept)",
                            "ports my-surface.lua out= in=", "import new-surface.lua",
                            "import new-surface.lua overwrite", "enable apc.lua",
                            "remove my-surface.lua"});

    // What did not happen is said in the client's terms.
    const auto answers = [&](ScriptChange::Status status) {
        api.controllers_.scriptAnswer = {status, "why"};
        return run(service, "controllerScripts.activate", object({{"name", "x.lua"}}));
    };
    CHECK(answers(ScriptChange::Status::NotFound).error.code == ErrorCode::NotFound);
    CHECK(answers(ScriptChange::Status::Invalid).error.code == ErrorCode::ValidationFailed);
    CHECK(answers(ScriptChange::Status::Invalid).error.message == "why");
    CHECK(answers(ScriptChange::Status::Exists).error.code == ErrorCode::Conflict);
    CHECK(answers(ScriptChange::Status::Failed).error.code == ErrorCode::InternalError);
    CHECK(answers(ScriptChange::Status::Unchanged).ok);
}

TEST_CASE("midiLearn arms a target and lets it go", "[remote][controllers]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    addTrack(api, 3, "Bass");

    const auto idle = run(service, "midiLearn.get", emptyInput());
    REQUIRE(idle.ok);
    REQUIRE(matchesSchema(idle, "midiLearn.get"));
    REQUIRE_FALSE(static_cast<bool>(idle.result["learning"]));
    REQUIRE(idle.result["target"].isVoid());

    // Without a name the target's own is used.
    const auto armed = run(service, "midiLearn.begin", object({{"target", volumeTarget(3)}}));
    REQUIRE(armed.ok);
    REQUIRE(matchesSchema(armed, "midiLearn.begin"));
    REQUIRE(static_cast<bool>(armed.result["learning"]));
    REQUIRE(armed.result["target"]["kind"].toString() == "track_volume");
    REQUIRE(armed.result["name"].toString() == juce::String::fromUTF8("Bass \xe2\x80\xba Volume"));
    REQUIRE(armed.result["label"].toString() == armed.result["name"].toString());

    const auto named =
        run(service, "midiLearn.begin", object({{"target", tempoTarget()}, {"name", "Speed"}}));
    REQUIRE(named.ok);
    REQUIRE(named.result["name"].toString() == "Speed");
    REQUIRE(named.result["label"].toString() == "Tempo");

    REQUIRE(run(service, "midiLearn.begin", object({{"target", volumeTarget(99)}})).error.code ==
            ErrorCode::NotFound);
    REQUIRE(run(service, "midiLearn.begin", object({{"target", object({{"kind", "nothing"}})}}))
                .error.code == ErrorCode::ValidationFailed);
    // A refused request leaves what was armed.
    REQUIRE(api.controllers_.learning.name == "Speed");

    // A send is learned by its bus; one the track does not have is not there.
    api.tracks_.tracks.front().sends.push_back(SendInfo{.busIndex = 2});
    const auto sendTarget = [](int bus) {
        return object({{"kind", "send_level"},
                       {"devicePath", toJson(makeDevicePathDto(ChainNodePath::trackLevel(3)))},
                       {"sendBusIndex", bus}});
    };
    const auto send = run(service, "midiLearn.begin", object({{"target", sendTarget(2)}}));
    REQUIRE(send.ok);
    REQUIRE(send.result["target"]["kind"].toString() == "send_level");
    REQUIRE(static_cast<int>(send.result["target"]["sendBusIndex"]) == 2);
    REQUIRE(send.result["name"].toString() == juce::String::fromUTF8("Bass \xe2\x80\xba Send 3"));
    REQUIRE(run(service, "midiLearn.begin", object({{"target", sendTarget(0)}})).error.code ==
            ErrorCode::NotFound);
    REQUIRE(api.controllers_.learning.name == juce::String::fromUTF8("Bass \xe2\x80\xba Send 3"));

    // A client knows a send by its id, not by its bus.
    const auto sendById = [&](const juce::String& sendId) {
        return run(service, "midiLearn.begin",
                   object({{"target",
                            object({{"kind", "send_level"},
                                    {"devicePath",
                                     toJson(makeDevicePathDto(ChainNodePath::trackLevel(3)))},
                                    {"sendId", sendId}})}}));
    };
    REQUIRE(run(service, "midiLearn.cancel", emptyInput()).ok);
    const auto listedSends = run(service, "sends.list", object({{"trackId", 3}}));
    REQUIRE(listedSends.ok);
    const auto byId = sendById(listedSends.result[0]["id"].toString());
    REQUIRE(byId.ok);
    REQUIRE(static_cast<int>(byId.result["target"]["sendBusIndex"]) == 2);
    // And is told which send a target means the same way.
    REQUIRE(byId.result["target"]["sendId"] == listedSends.result[0]["id"]);
    REQUIRE(run(service, "midiLearn.get", emptyInput()).result["target"]["sendId"] ==
            listedSends.result[0]["id"]);
    REQUIRE(sendById("send:none").error.code == ErrorCode::NotFound);

    const auto stopped = run(service, "midiLearn.cancel", emptyInput());
    REQUIRE(stopped.ok);
    REQUIRE_FALSE(static_cast<bool>(stopped.result["learning"]));
    REQUIRE(run(service, "midiLearn.cancel", emptyInput()).ok);
}

TEST_CASE("controllers are settings, learned bindings are edits", "[remote][controllers]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    api.controllers_.bound.bindings = {learned("b1", ControlTarget::tempo(), 7)};

    RequestContext reader;
    reader.scopes = ScopeSet{Scope::Read};
    REQUIRE(run(service, "controllerScripts.activate", object({{"name", "a.lua"}}), reader)
                .error.code == ErrorCode::PermissionDenied);
    for (const auto* operation :
         {"controllers.list", "bindings.list", "midiLearn.get", "controllerScripts.list"})
        REQUIRE(run(service, operation, emptyInput(), reader).ok);
    REQUIRE(run(service, "controllers.add", object({{"profileId", "p"}}), reader).error.code ==
            ErrorCode::PermissionDenied);
    REQUIRE(run(service, "midiLearn.begin", object({{"target", tempoTarget()}}), reader)
                .error.code == ErrorCode::PermissionDenied);
    REQUIRE(run(service, "bindings.remove", object({{"id", "b1"}}), reader).error.code ==
            ErrorCode::PermissionDenied);
    REQUIRE(run(service, "bindings.update", object({{"id", "b1"}, {"min", 0.5}}), reader)
                .error.code == ErrorCode::PermissionDenied);
    REQUIRE(run(service, "controllers.importProfile", object({{"path", "C:/p.json"}}), reader)
                .error.code == ErrorCode::PermissionDenied);

    RequestContext editor;
    editor.scopes = ScopeSet{Scope::Read, Scope::Edit};
    REQUIRE(run(service, "midiLearn.begin", object({{"target", tempoTarget()}}), editor).ok);
    REQUIRE(run(service, "midiLearn.cancel", emptyInput(), editor).ok);
    REQUIRE(run(service, "bindings.update", object({{"id", "b1"}, {"min", 0.5}}), editor).ok);
    REQUIRE(run(service, "bindings.clear", object({{"target", tempoTarget()}}), editor).ok);
    REQUIRE(run(service, "controllers.importProfile", object({{"path", "C:/p.json"}}), editor)
                .error.code == ErrorCode::PermissionDenied);
    REQUIRE(run(service, "controllers.add", object({{"profileId", "p"}}), editor).error.code ==
            ErrorCode::PermissionDenied);
    REQUIRE(run(service, "controllers.remove", object({{"id", "c1"}}), editor).error.code ==
            ErrorCode::PermissionDenied);

    RequestContext settings;
    settings.scopes = ScopeSet{Scope::Read, Scope::Settings};
    REQUIRE(run(service, "controllers.add", object({{"profileId", "p"}}), settings).ok);
    REQUIRE(run(service, "controllers.importProfile", object({{"path", "C:/p.json"}}), settings)
                .ok);
    REQUIRE(run(service, "controllerScripts.activate", object({{"name", "a.lua"}}), settings).ok);
    REQUIRE(run(service, "controllerScripts.remove", object({{"name", "a.lua"}}), editor)
                .error.code == ErrorCode::PermissionDenied);
    REQUIRE(run(service, "controllers.update", object({{"id", "c1"}, {"enabled", false}}),
                settings)
                .ok);
    REQUIRE(run(service, "midiLearn.begin", object({{"target", tempoTarget()}}), settings)
                .error.code == ErrorCode::PermissionDenied);
}
