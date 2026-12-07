// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <juce_events/juce_events.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <map>
#include <set>

#include "../../magda/daw/api/controllers_api_live.hpp"
#include "../../magda/daw/audio/midi/MidiLearnSession.hpp"
#include "../../magda/daw/core/controllers/ControllerProfile.hpp"
#include "../../magda/daw/core/controllers/BindingRegistry.hpp"
#include "../../magda/daw/core/controllers/ControllerProfileRegistry.hpp"
#include "../../magda/daw/core/controllers/ControllerRegistry.hpp"
#include "../../magda/daw/core/controllers/MidiLearnCoordinator.hpp"

using namespace magda;

namespace {

/**
 * The registries are the application's own singletons. Each test starts from empty ones,
 * puts back what was there, and writes nothing down: the config file is not this test's.
 */
struct Controllers {
    Controllers() {
        savedControllers = ControllerRegistry::getInstance().saveToConfig();
        savedGlobal = BindingRegistry::getInstance().saveGlobal();
        savedProject = BindingRegistry::getInstance().saveProject();
        clear();
        api.setPersist([this] { ++persisted; });
        api.setProjectChanged([this] { ++projectChanges; });
        api.setInputs([this] { return inputs; });
        inputs.add({"Launchkey MIDI", "in-1"});
        inputs.add({"Keys", "in-2"});
    }
    ~Controllers() {
        MidiLearnCoordinator::getInstance().cancelLearn();
        clear();
        ControllerRegistry::getInstance().loadFromConfig(savedControllers);
        BindingRegistry::getInstance().loadGlobal(savedGlobal);
        BindingRegistry::getInstance().loadProject(savedProject);
    }

    static void clear() {
        auto& controllers = ControllerRegistry::getInstance();
        for (const auto& controller : controllers.all())
            controllers.remove(controller.id);
        auto& bindings = BindingRegistry::getInstance();
        for (const auto& binding : bindings.bindings(BindingScope::Global))
            bindings.remove(BindingScope::Global, binding.id);
        bindings.clearProject();
    }

    /// A profile that ships with the application.
    static juce::String profile() {
        auto& profiles = ControllerProfileRegistry::getInstance();
        profiles.load();
        const auto all = profiles.all();
        return all.empty() ? juce::String() : all.front().id;
    }

    juce::var savedControllers;
    juce::var savedGlobal;
    juce::var savedProject;
    juce::Array<juce::MidiDeviceInfo> inputs;
    int persisted = 0;
    int projectChanges = 0;
    ControllersApiLive api;
};

}  // namespace

TEST_CASE("a controller is made from a profile and listens to one input",
          "[controllers][controllers_api]") {
    Controllers fixture;
    auto& api = fixture.api;
    const auto profile = Controllers::profile();
    REQUIRE(profile.isNotEmpty());

    const auto empty = api.controllers();
    REQUIRE(empty.controllers.empty());
    REQUIRE_FALSE(empty.profiles.empty());
    REQUIRE(empty.inputs.size() == 2);

    juce::String first;
    REQUIRE(api.addController("no.such.profile", {}, first) ==
            "there is no controller profile no.such.profile");
    REQUIRE(api.addController(profile, "in-9", first) == "there is no MIDI input in-9");
    REQUIRE(api.controllers().controllers.empty());
    REQUIRE(fixture.persisted == 0);

    // By the input's name as well as its identifier.
    REQUIRE(api.addController(profile, "Launchkey MIDI", first).isEmpty());
    REQUIRE(fixture.persisted == 1);
    auto listed = api.controllers();
    REQUIRE(listed.controllers.size() == 1);
    REQUIRE(listed.controllers[0].id == first);
    REQUIRE(listed.controllers[0].inputPort == "in-1");
    REQUIRE(listed.controllers[0].inputPortName == "Launchkey MIDI");
    REQUIRE(listed.controllers[0].enabled);
    REQUIRE(listed.controllers[0].connected);
    REQUIRE(listed.controllers[0].bindings > 0);
    REQUIRE(listed.revision > empty.revision);

    // A second one on the same input takes it over: one fires per input.
    juce::String second;
    REQUIRE(api.addController(profile, "in-1", second).isEmpty());
    listed = api.controllers();
    REQUIRE(listed.controllers.size() == 2);
    REQUIRE_FALSE(listed.controllers[0].enabled);
    REQUIRE(listed.controllers[1].enabled);

    // Switching the first back on switches the second off.
    REQUIRE(api.updateController(first, std::nullopt, true).isEmpty());
    listed = api.controllers();
    REQUIRE(listed.controllers[0].enabled);
    REQUIRE_FALSE(listed.controllers[1].enabled);

    // Another input for the second; then that input for the first leaves the second without one.
    REQUIRE(api.updateController(second, juce::String("in-2"), true).isEmpty());
    listed = api.controllers();
    REQUIRE(listed.controllers[1].inputPort == "in-2");
    REQUIRE(listed.controllers[1].enabled);
    REQUIRE(listed.controllers[0].enabled);
    REQUIRE(api.updateController(first, juce::String("in-2"), std::nullopt).isEmpty());
    listed = api.controllers();
    REQUIRE(listed.controllers[0].inputPort == "in-2");
    REQUIRE(listed.controllers[1].inputPort.isEmpty());

    REQUIRE(api.updateController(first, juce::String("in-9"), std::nullopt) ==
            "there is no MIDI input in-9");
    REQUIRE(api.updateController("nope", std::nullopt, false) == "there is no controller nope");
    REQUIRE(api.updateController(first, juce::String(), false).isEmpty());
    listed = api.controllers();
    REQUIRE(listed.controllers[0].inputPort.isEmpty());
    REQUIRE_FALSE(listed.controllers[0].enabled);
    REQUIRE_FALSE(listed.controllers[0].connected);

    REQUIRE_FALSE(api.removeController("nope"));
    REQUIRE(api.removeController(first));
    REQUIRE(api.removeController(second));
    REQUIRE(api.controllers().controllers.empty());
    REQUIRE(BindingRegistry::getInstance().bindings(BindingScope::Global).empty());
}

TEST_CASE("bindings are listed with what they drive, and removed", "[controllers][controllers_api]") {
    Controllers fixture;
    auto& api = fixture.api;
    const auto profile = Controllers::profile();
    REQUIRE(profile.isNotEmpty());
    juce::String controller;
    REQUIRE(api.addController(profile, "in-1", controller).isEmpty());
    const auto fromProfile = api.bindings().bindings.size();
    REQUIRE(fromProfile > 0);

    // What a learn would leave: a control of a port, bound to the tempo, in the project.
    LearnCapture capture;
    capture.portId = "in-2";
    capture.portName = "Keys";
    capture.controllerId = juce::Uuid::null();  // a port no controller is registered for
    capture.msgType = BindingMsgType::CC;
    capture.channel = 3;
    capture.number = 21;
    MidiLearnCoordinator::getInstance().bindCapture(ControlTarget::tempo(), capture);

    const auto listed = api.bindings();
    REQUIRE(listed.bindings.size() == fromProfile + 1);
    // The project's own come first.
    const auto& learned = listed.bindings.front();
    REQUIRE(learned.project);
    REQUIRE_FALSE(learned.osc);
    REQUIRE(learned.port == "Keys");
    REQUIRE(learned.controllerId.isEmpty());
    REQUIRE(learned.message == "cc");
    REQUIRE(learned.number == 21);
    REQUIRE(learned.channel == 0);  // any channel
    REQUIRE(learned.targetKind == "control");
    REQUIRE(learned.target.has_value());
    REQUIRE(learned.target->kind == ControlTarget::Kind::Tempo);
    REQUIRE(learned.mode == "absolute");
    REQUIRE(learned.curve == "linear");
    const auto& knob = listed.bindings.back();
    REQUIRE_FALSE(knob.project);
    REQUIRE(knob.controllerId == controller);
    REQUIRE(knob.controllerName.isNotEmpty());

    // Clearing a target takes what was learned for it and nothing else.
    const int persistedBefore = fixture.persisted;
    REQUIRE(api.clearBindings(ControlTarget::tempo()) == 1);
    REQUIRE(api.clearBindings(ControlTarget::tempo()) == 0);
    REQUIRE(api.bindings().bindings.size() == fromProfile);
    REQUIRE(fixture.persisted == persistedBefore);  // the project's, not the application's
    REQUIRE(fixture.projectChanges == 1);

    // One binding by its id: a controller's own is the application's and is written down.
    REQUIRE_FALSE(api.removeBinding("nope"));
    REQUIRE(api.removeBinding(knob.id));
    REQUIRE(api.bindings().bindings.size() == fromProfile - 1);
    REQUIRE(fixture.persisted == persistedBefore + 1);
}

TEST_CASE("a binding's mode, range and curve change where it is kept",
          "[controllers][controllers_api]") {
    Controllers fixture;
    auto& api = fixture.api;
    auto& registry = BindingRegistry::getInstance();

    LearnCapture capture;
    capture.portId = "in-2";
    capture.portName = "Keys";
    capture.controllerId = juce::Uuid::null();
    capture.msgType = BindingMsgType::CC;
    capture.number = 21;
    MidiLearnCoordinator::getInstance().bindCapture(ControlTarget::tempo(), capture);
    const auto learned = api.bindings().bindings.front();
    REQUIRE(learned.project);
    const int changes = fixture.projectChanges;

    BindingEdit edit;
    edit.mode = "relative_2scomp";
    edit.min = 0.75f;
    edit.max = 0.25f;  // the other way round: the control is inverted
    edit.curve = "exp";
    REQUIRE(api.updateBinding(learned.id, edit) == BindingUpdateStatus::Updated);
    const auto after = api.bindings().bindings.front();
    REQUIRE(after.id == learned.id);
    REQUIRE(after.mode == "relative_2scomp");
    REQUIRE(after.min == 0.75f);
    REQUIRE(after.max == 0.25f);
    REQUIRE(after.curve == "exp");
    REQUIRE(after.target.has_value());
    // The router reads the registry: this is what turns the next message.
    const auto held = registry.bindings(BindingScope::Project);
    REQUIRE(held.size() == 1);
    REQUIRE(held[0].mode == BindingMode::Relative2sComp);
    REQUIRE(held[0].range.curve == BindingCurve::Exp);
    // The project's own: the project is told, the application's file is left alone.
    REQUIRE(fixture.projectChanges == changes + 1);
    REQUIRE(fixture.persisted == 0);

    // The same again, and a name that is none, change nothing.
    REQUIRE(api.updateBinding(learned.id, edit) == BindingUpdateStatus::Unchanged);
    BindingEdit unknown;
    unknown.mode = "sideways";
    REQUIRE(api.updateBinding(learned.id, unknown) == BindingUpdateStatus::Unchanged);
    REQUIRE(fixture.projectChanges == changes + 1);
    REQUIRE(api.updateBinding("nope", edit) == BindingUpdateStatus::NotFound);

    // One the application keeps is written down; a profile's rule is the profile's.
    Binding global;
    global.id = juce::Uuid();
    global.source.portKey = "Keys";
    global.source.msgType = BindingMsgType::CC;
    global.source.number = 30;
    global.target = Target{ControlTarget::tempo()};
    registry.add(BindingScope::Global, global);
    Binding rule = global;
    rule.id = juce::Uuid();
    ResolverRef resolver;
    resolver.kind = "focused_device_macro";
    rule.target = Target{resolver};
    registry.add(BindingScope::Global, rule);

    BindingEdit half;
    half.max = 0.5f;
    REQUIRE(api.updateBinding(global.id.toDashedString(), half) == BindingUpdateStatus::Updated);
    REQUIRE(fixture.persisted == 1);
    REQUIRE(fixture.projectChanges == changes + 1);
    REQUIRE(api.updateBinding(rule.id.toDashedString(), half) == BindingUpdateStatus::OfProfile);
    REQUIRE(fixture.persisted == 1);
}

TEST_CASE("a profile file is kept among the user's own", "[controllers][controllers_api]") {
    Controllers fixture;
    auto& api = fixture.api;
    const auto bundled = Controllers::profile();
    REQUIRE(bundled.isNotEmpty());

    struct Folder {
        juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("magda-profile-import-" + juce::Uuid().toString());
        Folder() {
            root.createDirectory();
        }
        ~Folder() {
            root.deleteRecursively();
        }
    } folder;
    const auto kept = folder.root.getChildFile("kept");
    api.setProfilesFolder(kept);
    REQUIRE(api.controllers().profilesFolder == kept.getFullPathName());

    // A real profile under an id of its own.
    auto profile = *ControllerProfileRegistry::getInstance().findById(bundled);
    profile.id = "test.imported-surface";
    const auto source = folder.root.getChildFile("surface.json");
    REQUIRE(source.replaceWithText(juce::JSON::toString(encodeControllerProfile(profile))));

    REQUIRE(api.importProfile(folder.root.getChildFile("missing.json"), false).status ==
            ProfileImport::Status::NotFound);
    const auto notJson = folder.root.getChildFile("notes.json");
    REQUIRE(notJson.replaceWithText("not json at all {"));
    const auto refused = api.importProfile(notJson, false);
    REQUIRE(refused.status == ProfileImport::Status::Invalid);
    REQUIRE(refused.message.isNotEmpty());
    const auto notProfile = folder.root.getChildFile("other.json");
    REQUIRE(notProfile.replaceWithText("{\"tempo\": 120}"));
    REQUIRE(api.importProfile(notProfile, false).status == ProfileImport::Status::Invalid);
    REQUIRE_FALSE(kept.isDirectory());  // nothing was kept of what was refused

    const auto revision = api.controllers().revision;
    const auto imported = api.importProfile(source, false);
    REQUIRE(imported.status == ProfileImport::Status::Imported);
    REQUIRE(imported.profileId == "test.imported-surface");
    const auto destination =
        kept.getChildFile(ControllerProfileRegistry::filenameForProfileId(profile.id));
    REQUIRE(destination.existsAsFile());
    REQUIRE(destination.loadFileAsString() == source.loadFileAsString());
    REQUIRE(api.controllers().revision > revision);

    // The user has it now: it is replaced only when told to.
    profile.name = "Renamed surface";
    REQUIRE(source.replaceWithText(juce::JSON::toString(encodeControllerProfile(profile))));
    REQUIRE(api.importProfile(source, false).status == ProfileImport::Status::Exists);
    REQUIRE_FALSE(destination.loadFileAsString() == source.loadFileAsString());
    REQUIRE(api.importProfile(source, true).status == ProfileImport::Status::Imported);
    REQUIRE(destination.loadFileAsString() == source.loadFileAsString());
    // The file that is kept already is itself the profile.
    REQUIRE(api.importProfile(destination, false).status == ProfileImport::Status::Imported);
}

TEST_CASE("a learn is armed, seen and let go", "[controllers][controllers_api]") {
    Controllers fixture;
    auto& api = fixture.api;

    const auto idle = api.learn();
    REQUIRE_FALSE(idle.learning);
    REQUIRE_FALSE(idle.target.has_value());
    REQUIRE_FALSE(api.cancelLearn());

    api.beginLearn(ControlTarget::trackVolume(4), "Bass volume");
    const auto armed = api.learn();
    REQUIRE(armed.learning);
    REQUIRE(armed.target.has_value());
    REQUIRE(armed.target->kind == ControlTarget::Kind::TrackVolume);
    REQUIRE(armed.target->devicePath.trackId == 4);
    REQUIRE(armed.name == "Bass volume");
    REQUIRE(armed.revision > idle.revision);

    // Arming another target replaces the first.
    api.beginLearn(ControlTarget::tempo(), "Tempo");
    REQUIRE(api.learn().target->kind == ControlTarget::Kind::Tempo);

    // A send keeps its bus while it waits.
    api.beginLearn(ControlTarget::sendLevel(4, 2), "Bass send 3");
    REQUIRE(api.learn().target.has_value());
    REQUIRE(*api.learn().target == ControlTarget::sendLevel(4, 2));

    REQUIRE(api.cancelLearn());
    const auto after = api.learn();
    REQUIRE_FALSE(after.learning);
    REQUIRE(after.name.isEmpty());
    REQUIRE(after.revision > armed.revision);
}
