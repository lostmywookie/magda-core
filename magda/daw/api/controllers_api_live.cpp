// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "controllers_api_live.hpp"

#include <algorithm>
#include <tuple>

#include "../core/Config.hpp"
#include "../core/StringTable.hpp"
#include "../core/aliases/AliasRegistry.hpp"
#include "../core/aliases/ChainContext.hpp"
#include "../core/aliases/ResolverRegistry.hpp"
#include "../core/aliases/TargetResolver.hpp"
#include "../core/controllers/ControllerActivation.hpp"
#include "../core/controllers/ControllerProfile.hpp"
#include "../core/controllers/ControllerProfileRegistry.hpp"
#include "../project/ProjectManager.hpp"

namespace magda {

namespace {

const char* messageName(BindingMsgType type) {
    switch (type) {
        case BindingMsgType::CC:
            return "cc";
        case BindingMsgType::Note:
            return "note";
        case BindingMsgType::PitchBend:
            return "pitch_bend";
        case BindingMsgType::NRPN:
            return "nrpn";
    }
    return "cc";
}

const char* modeName(BindingMode mode) {
    switch (mode) {
        case BindingMode::Absolute:
            return "absolute";
        case BindingMode::Relative2sComp:
            return "relative_2scomp";
        case BindingMode::RelativeSignMag:
            return "relative_signmag";
        case BindingMode::RelativeBinOff:
            return "relative_binoff";
        case BindingMode::Toggle:
            return "toggle";
    }
    return "absolute";
}

const char* curveName(BindingCurve curve) {
    switch (curve) {
        case BindingCurve::Linear:
            return "linear";
        case BindingCurve::Log:
            return "log";
        case BindingCurve::Exp:
            return "exp";
        case BindingCurve::SCurve:
            return "scurve";
    }
    return "linear";
}

std::optional<BindingMode> modeFromName(const juce::String& name) {
    for (const auto mode :
         {BindingMode::Absolute, BindingMode::Relative2sComp, BindingMode::RelativeSignMag,
          BindingMode::RelativeBinOff, BindingMode::Toggle})
        if (name == modeName(mode))
            return mode;
    return std::nullopt;
}

std::optional<BindingCurve> curveFromName(const juce::String& name) {
    for (const auto curve :
         {BindingCurve::Linear, BindingCurve::Log, BindingCurve::Exp, BindingCurve::SCurve})
        if (name == curveName(curve))
            return curve;
    return std::nullopt;
}

/// An input by its identifier, or by its name where the identifier has gone stale.
const juce::MidiDeviceInfo* findInput(const juce::Array<juce::MidiDeviceInfo>& inputs,
                                      const juce::String& port) {
    for (const auto& input : inputs)
        if (input.identifier == port)
            return &input;
    for (const auto& input : inputs)
        if (input.name == port)
            return &input;
    return nullptr;
}

std::optional<Controller> findController(const juce::String& id) {
    if (id.isEmpty())
        return std::nullopt;
    for (const auto& controller : ControllerRegistry::getInstance().all())
        if (controller.id.toDashedString() == id)
            return controller;
    return std::nullopt;
}

void dropBindings(const ControllerId& id) {
    auto& bindings = BindingRegistry::getInstance();
    bindings.removeAllForController(BindingScope::Global, id);
    bindings.removeAllForController(BindingScope::Project, id);
}

/// One controller fires on a port: the others that listen to it are switched off.
void silenceOthersOn(const juce::String& port, const ControllerId& keep) {
    if (port.isEmpty())
        return;
    for (const auto& other : ControllerRegistry::getInstance().all())
        if (other.id != keep && other.inputPort == port)
            dropBindings(other.id);
}

juce::String resolverName(const ResolverRef& resolver) {
    juce::String name = resolver.kind;
    const auto& keys = resolver.args.getAllKeys();
    if (keys.isEmpty())
        return name;
    juce::StringArray parts;
    for (const auto& key : keys)
        parts.add(key + "=" + resolver.args[key]);
    return name + " (" + parts.joinIntoString(", ") + ")";
}

}  // namespace

ControllersApiLive::ControllersApiLive() {
    ControllerRegistry::getInstance().addListener(this);
    BindingRegistry::getInstance().addListener(this);
    MidiLearnCoordinator::getInstance().addListener(this);
}

ControllersApiLive::~ControllersApiLive() {
    MidiLearnCoordinator::getInstance().removeListener(this);
    BindingRegistry::getInstance().removeListener(this);
    ControllerRegistry::getInstance().removeListener(this);
}

juce::Array<juce::MidiDeviceInfo> ControllersApiLive::liveInputs() const {
    return inputs_ ? inputs_() : juce::MidiInput::getAvailableDevices();
}

juce::File ControllersApiLive::profilesFolder() const {
    return profilesFolder_ != juce::File() ? profilesFolder_
                                           : ControllerProfileRegistry::userControllersDirectory();
}

void ControllersApiLive::persist() const {
    if (persist_) {
        persist_();
        return;
    }
    auto& config = Config::getInstance();
    config.setControllers(ControllerRegistry::getInstance().saveToConfig());
    config.setGlobalBindings(BindingRegistry::getInstance().saveGlobal());
    config.save();
}

void ControllersApiLive::projectChanged() const {
    if (projectChanged_)
        projectChanged_();
    else
        ProjectManager::getInstance().markDirty();
}

// ---------------------------------------------------------------------------
// Controllers
// ---------------------------------------------------------------------------

ControllersView ControllersApiLive::controllers() {
    const auto inputs = liveInputs();
    auto& registry = ControllerRegistry::getInstance();
    // An interface that was replugged may come back under another identifier.
    if (registry.rematchInputPorts(inputs))
        persist();

    ControllersView view;
    const auto& bindingRegistry = BindingRegistry::getInstance();
    const auto global = bindingRegistry.bindings(BindingScope::Global);
    const auto project = bindingRegistry.bindings(BindingScope::Project);
    for (const auto& controller : registry.all()) {
        const auto ofController = [&](const Binding& binding) {
            return binding.source.controllerId == controller.id;
        };
        ControllerView row;
        row.id = controller.id.toDashedString();
        row.name = controller.name;
        row.vendor = controller.vendor;
        row.profileId = controller.profileId;
        row.inputPort = controller.inputPort;
        row.inputPortName = controller.inputPortName;
        if (const auto* input = findInput(inputs, controller.inputPort))
            row.inputPortName = input->name;
        row.bindings = static_cast<int>(std::ranges::count_if(global, ofController) +
                                        std::ranges::count_if(project, ofController));
        row.enabled = row.bindings > 0;
        row.connected = controllers::isControllerConnected(controller, inputs);
        view.controllers.push_back(std::move(row));
    }

    auto& profiles = ControllerProfileRegistry::getInstance();
    profiles.load();  // a profile dropped into the folder since the last look
    for (const auto& profile : profiles.all())
        view.profiles.push_back({profile.id, profile.vendor, profile.name,
                                 static_cast<int>(profile.controls.size())});

    for (const auto& input : inputs)
        view.inputs.push_back({input.identifier, input.name});

    view.revision = revision_;
    view.profilesFolder = profilesFolder().getFullPathName();
    return view;
}

ProfileImport ControllersApiLive::importProfile(const juce::File& file, bool overwrite) {
    ProfileImport result;
    if (!file.existsAsFile()) {
        result.status = ProfileImport::Status::NotFound;
        result.message = "there is no file " + file.getFullPathName();
        return result;
    }

    // The steps of the Controllers page's "Add profile", without its dialogs.
    result.status = ProfileImport::Status::Invalid;
    const auto parsed = juce::JSON::parse(file.loadFileAsString());
    if (parsed.isVoid()) {
        result.message = "the file is not JSON";
        return result;
    }
    std::vector<ProfileValidationIssue> issues;
    const auto profile = decodeControllerProfile(parsed, &issues);
    if (profile) {
        const auto crossField = validateControllerProfile(*profile);
        issues.insert(issues.end(), crossField.begin(), crossField.end());
    }
    if (!profile || !issues.empty()) {
        juce::StringArray problems;
        for (const auto& issue : issues)
            problems.add(tr(issue.key).replace("{0}", issue.arg));
        result.message = problems.isEmpty()
                             ? juce::String("the file is not a controller profile")
                             : "the profile is not valid: " + problems.joinIntoString("; ");
        return result;
    }

    result.profileId = profile->id;
    const auto folder = profilesFolder();
    if (!folder.isDirectory()) {
        if (const auto made = folder.createDirectory(); made.failed()) {
            result.status = ProfileImport::Status::Failed;
            result.message = "the profiles folder could not be made: " + made.getErrorMessage();
            return result;
        }
    }
    const auto destination =
        folder.getChildFile(ControllerProfileRegistry::filenameForProfileId(profile->id));
    if (destination != file) {
        if (destination.existsAsFile() && !overwrite) {
            result.status = ProfileImport::Status::Exists;
            result.message = "there is a profile " + profile->id + " already";
            return result;
        }
        if (!file.copyFileTo(destination)) {
            result.status = ProfileImport::Status::Failed;
            result.message = "the file could not be copied to " + destination.getFullPathName();
            return result;
        }
    }

    ControllerProfileRegistry::getInstance().load();
    ++revision_;
    result.status = ProfileImport::Status::Imported;
    result.message = {};
    return result;
}

juce::String ControllersApiLive::addController(const juce::String& profileId,
                                               const juce::String& inputPort,
                                               juce::String& newId) {
    auto& profiles = ControllerProfileRegistry::getInstance();
    profiles.load();
    const auto profile = profiles.findById(profileId);
    if (!profile)
        return "there is no controller profile " + profileId;

    juce::String port;
    juce::String portName;
    if (inputPort.isNotEmpty()) {
        const auto inputs = liveInputs();
        const auto* input = findInput(inputs, inputPort);
        if (input == nullptr)
            return "there is no MIDI input " + inputPort;
        port = input->identifier;
        portName = input->name;
    }

    auto made = materialiseControllerFromProfile(*profile, port, {}, portName);
    silenceOthersOn(port, made.controller.id);
    ControllerRegistry::getInstance().add(made.controller);
    for (const auto& binding : made.bindings)
        BindingRegistry::getInstance().add(BindingScope::Global, binding);
    persist();
    newId = made.controller.id.toDashedString();
    return {};
}

juce::String ControllersApiLive::updateController(const juce::String& id,
                                                  const std::optional<juce::String>& inputPort,
                                                  const std::optional<bool>& enabled) {
    auto controller = findController(id);
    if (!controller)
        return "there is no controller " + id;

    // Everything is checked before anything is changed.
    juce::String port = controller->inputPort;
    juce::String portName = controller->inputPortName;
    if (inputPort) {
        if (inputPort->isEmpty()) {
            port = {};
            portName = {};
        } else {
            const auto inputs = liveInputs();
            const auto* input = findInput(inputs, *inputPort);
            if (input == nullptr)
                return "there is no MIDI input " + *inputPort;
            port = input->identifier;
            portName = input->name;
        }
    }

    auto& bindings = BindingRegistry::getInstance();
    const bool isEnabled = bindings.hasAnyBindingForController(controller->id);
    const bool enable = enabled && *enabled && !isEnabled;
    const bool disable = enabled && !*enabled && isEnabled;
    std::optional<ControllerProfile> profile;
    if (enable) {
        profile = ControllerProfileRegistry::getInstance().findById(controller->profileId);
        if (!profile)
            return "the controller's profile is not installed: " + controller->profileId;
    }

    auto& registry = ControllerRegistry::getInstance();
    if (port != controller->inputPort || portName != controller->inputPortName) {
        // A port belongs to one row: the others that had it are left without one.
        if (port.isNotEmpty()) {
            for (auto other : registry.all()) {
                if (other.id == controller->id || other.inputPort != port)
                    continue;
                other.inputPort = {};
                other.inputPortName = {};
                registry.update(other);
            }
        }
        controller->inputPort = port;
        controller->inputPortName = portName;
        registry.update(*controller);
    }

    if (disable) {
        dropBindings(controller->id);
    } else if (enable) {
        silenceOthersOn(controller->inputPort, controller->id);
        auto made = materialiseControllerFromProfile(*profile, controller->inputPort,
                                                     controller->outputPort,
                                                     controller->inputPortName);
        for (auto& binding : made.bindings) {
            binding.source.controllerId = controller->id;
            bindings.add(BindingScope::Global, binding);
        }
    }

    persist();
    return {};
}

bool ControllersApiLive::removeController(const juce::String& id) {
    const auto controller = findController(id);
    if (!controller)
        return false;
    dropBindings(controller->id);
    ControllerRegistry::getInstance().remove(controller->id);
    persist();
    return true;
}

// ---------------------------------------------------------------------------
// Bindings
// ---------------------------------------------------------------------------

BindingsView ControllersApiLive::bindings() {
    BindingsView view;
    view.revision = revision_;

    DefaultChainContext context;
    const TargetResolver resolver{AliasRegistry::getInstance(), ResolverRegistry::getInstance(),
                                  context};
    const auto& controllers = ControllerRegistry::getInstance();

    const auto addScope = [&](BindingScope scope) {
        for (const auto& binding : BindingRegistry::getInstance().bindings(scope)) {
            BindingView row;
            row.id = binding.id.toDashedString();
            row.project = scope == BindingScope::Project;
            row.osc = binding.source.isOsc();
            if (row.osc) {
                row.oscAddress = binding.source.oscAddress;
                row.oscArgIndex = binding.source.oscArgIndex;
            } else {
                row.port = binding.source.portKey;
                if (!binding.source.controllerId.isNull()) {
                    row.controllerId = binding.source.controllerId.toDashedString();
                    if (const auto controller = controllers.find(binding.source.controllerId))
                        row.controllerName = controller->name;
                }
                row.message = messageName(binding.source.msgType);
                row.channel = binding.source.channel;
                row.number = binding.source.number;
            }

            if (const auto* alias = std::get_if<AliasRef>(&binding.target)) {
                row.targetKind = "alias";
                row.targetName = alias->name;
            } else if (const auto* resolverRef = std::get_if<ResolverRef>(&binding.target)) {
                row.targetKind = "resolver";
                row.targetName = resolverName(*resolverRef);
            } else {
                row.targetKind = "control";
            }
            if (const auto resolved = resolver.resolve(binding.target); resolved.ok())
                row.target = resolved.target;

            row.mode = modeName(binding.mode);
            row.min = binding.range.min;
            row.max = binding.range.max;
            row.curve = curveName(binding.range.curve);
            view.bindings.push_back(std::move(row));
        }
    };
    addScope(BindingScope::Project);
    addScope(BindingScope::Global);
    return view;
}

bool ControllersApiLive::removeBinding(const juce::String& id) {
    if (id.isEmpty())
        return false;
    auto& registry = BindingRegistry::getInstance();
    for (const auto scope : {BindingScope::Project, BindingScope::Global}) {
        for (const auto& binding : registry.bindings(scope)) {
            if (binding.id.toDashedString() != id)
                continue;
            registry.remove(scope, binding.id);
            if (scope == BindingScope::Global)
                persist();
            else
                projectChanged();
            return true;
        }
    }
    return false;
}

BindingUpdateStatus ControllersApiLive::updateBinding(const juce::String& id,
                                                      const BindingEdit& edit) {
    if (id.isEmpty())
        return BindingUpdateStatus::NotFound;
    auto& registry = BindingRegistry::getInstance();
    for (const auto scope : {BindingScope::Project, BindingScope::Global}) {
        for (const auto& binding : registry.bindings(scope)) {
            if (binding.id.toDashedString() != id)
                continue;
            if (std::holds_alternative<ResolverRef>(binding.target))
                return BindingUpdateStatus::OfProfile;

            Binding changed = binding;
            if (edit.mode)
                changed.mode = modeFromName(*edit.mode).value_or(binding.mode);
            if (edit.min)
                changed.range.min = juce::jlimit(0.0f, 1.0f, *edit.min);
            if (edit.max)
                changed.range.max = juce::jlimit(0.0f, 1.0f, *edit.max);
            if (edit.curve)
                changed.range.curve = curveFromName(*edit.curve).value_or(binding.range.curve);
            if (changed.mode == binding.mode && changed.range == binding.range)
                return BindingUpdateStatus::Unchanged;

            // The router reads the binding for every message: the next one is turned this way.
            registry.update(scope, changed);
            if (scope == BindingScope::Global)
                persist();
            else
                projectChanged();
            return BindingUpdateStatus::Updated;
        }
    }
    return BindingUpdateStatus::NotFound;
}

int ControllersApiLive::clearBindings(const ControlTarget& target) {
    const auto globalBefore = BindingRegistry::getInstance().bindings(BindingScope::Global).size();
    // The coordinator tells its listeners; the project is marked changed there.
    const int removed = MidiLearnCoordinator::getInstance().clearMappings(target);
    if (BindingRegistry::getInstance().bindings(BindingScope::Global).size() != globalBefore)
        persist();
    return removed;
}

// ---------------------------------------------------------------------------
// Controller scripts
// ---------------------------------------------------------------------------

namespace {

ScriptChange scriptChange(ScriptChange::Status status, const juce::String& message = {}) {
    return {status, message};
}

bool hasPort(const juce::Array<juce::MidiDeviceInfo>& ports, const juce::String& id) {
    for (const auto& port : ports)
        if (port.identifier == id)
            return true;
    return false;
}

}  // namespace

juce::Array<juce::MidiDeviceInfo> ControllersApiLive::liveOutputs() const {
    return outputs_ ? outputs_() : juce::MidiOutput::getAvailableDevices();
}

std::optional<juce::File> ControllersApiLive::listedScript(const juce::String& name) const {
    if (name.isEmpty() || !scripts_.listed)
        return std::nullopt;
    for (const auto& file : scripts_.listed())
        if (file.getFileName() == name)
            return file;
    return std::nullopt;
}

ControllerScriptsView ControllersApiLive::scripts() {
    ControllerScriptsView view;
    if (!scripts_.listed)
        return view;

    view.available = true;
    view.active = scripts_.active ? scripts_.active() : juce::String();
    view.error = scripts_.lastError ? scripts_.lastError() : juce::String();
    view.folder = scripts_.folder ? scripts_.folder().getFullPathName() : juce::String();
    for (const auto& file : scripts_.listed()) {
        ControllerScriptView row;
        row.name = file.getFileName();
        row.factory = scripts_.isFactory && scripts_.isFactory(file);
        row.active = row.name == view.active;
        if (scripts_.ports)
            std::tie(row.midiOutputPort, row.dawInputPort) = scripts_.ports(row.name);
        view.scripts.push_back(std::move(row));
    }
    if (scripts_.offered)
        for (const auto& file : scripts_.offered())
            view.offered.add(file.getFileName());
    for (const auto& input : liveInputs())
        view.inputs.push_back({input.identifier, input.name});
    for (const auto& output : liveOutputs())
        view.outputs.push_back({output.identifier, output.name});
    return view;
}

ScriptChange ControllersApiLive::activateScript(const juce::String& name) {
    if (!scripts_.listed || !scripts_.load)
        return scriptChange(ScriptChange::Status::Unavailable);
    const auto file = listedScript(name);
    if (!file)
        return scriptChange(ScriptChange::Status::NotFound, "there is no script " + name);
    if (scripts_.active && scripts_.active() == name)
        return scriptChange(ScriptChange::Status::Unchanged);
    if (!scripts_.load(*file))
        return scriptChange(ScriptChange::Status::Invalid,
                            name + " did not load: " +
                                (scripts_.lastError ? scripts_.lastError() : juce::String()));
    return scriptChange(ScriptChange::Status::Done);
}

ScriptChange ControllersApiLive::deactivateScript() {
    if (!scripts_.active || !scripts_.unload)
        return scriptChange(ScriptChange::Status::Unavailable);
    if (scripts_.active().isEmpty())
        return scriptChange(ScriptChange::Status::Unchanged);
    scripts_.unload();
    return scriptChange(ScriptChange::Status::Done);
}

ScriptChange ControllersApiLive::reloadScript() {
    if (!scripts_.listed || !scripts_.reload)
        return scriptChange(ScriptChange::Status::Unavailable);
    if (scripts_.listed().empty())
        return scriptChange(ScriptChange::Status::Unchanged);
    if (!scripts_.reload())
        return scriptChange(ScriptChange::Status::Invalid,
                            "the script did not load: " +
                                (scripts_.lastError ? scripts_.lastError() : juce::String()));
    return scriptChange(ScriptChange::Status::Done);
}

ScriptChange ControllersApiLive::setScriptPorts(const juce::String& name,
                                                const std::optional<juce::String>& midiOutputPort,
                                                const std::optional<juce::String>& dawInputPort) {
    if (!scripts_.ports || !scripts_.setPorts)
        return scriptChange(ScriptChange::Status::Unavailable);
    if (!listedScript(name))
        return scriptChange(ScriptChange::Status::NotFound, "there is no script " + name);
    if (midiOutputPort && midiOutputPort->isNotEmpty() && !hasPort(liveOutputs(), *midiOutputPort))
        return scriptChange(ScriptChange::Status::Invalid,
                            "there is no MIDI output " + *midiOutputPort);
    if (dawInputPort && dawInputPort->isNotEmpty() && !hasPort(liveInputs(), *dawInputPort))
        return scriptChange(ScriptChange::Status::Invalid,
                            "there is no MIDI input " + *dawInputPort);

    const auto before = scripts_.ports(name);
    const auto output = midiOutputPort.value_or(before.first);
    const auto input = dawInputPort.value_or(before.second);
    if (output == before.first && input == before.second)
        return scriptChange(ScriptChange::Status::Unchanged);
    scripts_.setPorts(name, output, input);
    return scriptChange(ScriptChange::Status::Done);
}

ScriptChange ControllersApiLive::importScript(const juce::File& file, bool overwrite) {
    if (!scripts_.folder)
        return scriptChange(ScriptChange::Status::Unavailable);
    if (!file.existsAsFile())
        return scriptChange(ScriptChange::Status::NotFound,
                            "there is no file " + file.getFullPathName());
    if (!file.hasFileExtension("lua"))
        return scriptChange(ScriptChange::Status::Invalid, "a controller script is a .lua file");

    const auto folder = scripts_.folder();
    if (!folder.isDirectory())
        return scriptChange(ScriptChange::Status::Failed, "the scripts folder is not there");
    const auto destination = folder.getChildFile(file.getFileName());
    if (destination == file)
        return scriptChange(ScriptChange::Status::Unchanged);
    if (destination.existsAsFile() && !overwrite)
        return scriptChange(ScriptChange::Status::Exists,
                            "there is a script " + file.getFileName() + " already");
    if (!file.copyFileTo(destination))
        return scriptChange(ScriptChange::Status::Failed,
                            "the file could not be copied to " + destination.getFullPathName());
    return scriptChange(ScriptChange::Status::Done);
}

ScriptChange ControllersApiLive::setFactoryScriptEnabled(const juce::String& name, bool enabled) {
    if (!scripts_.listed || !scripts_.offered || !scripts_.setFactoryEnabled || !scripts_.isFactory)
        return scriptChange(ScriptChange::Status::Unavailable);
    const auto offered = [&] {
        for (const auto& file : scripts_.offered())
            if (file.getFileName() == name)
                return true;
        return false;
    }();
    const auto listed = listedScript(name);
    const bool on = listed && scripts_.isFactory(*listed);
    if (!offered && !on)
        return scriptChange(ScriptChange::Status::NotFound, "there is no factory script " + name);
    if (enabled == on)
        return scriptChange(ScriptChange::Status::Unchanged);

    scripts_.setFactoryEnabled(name, enabled);
    // One that runs stops with its listing, as on the Lua page.
    if (!enabled && scripts_.active && scripts_.unload && scripts_.active() == name)
        scripts_.unload();
    return scriptChange(ScriptChange::Status::Done);
}

ScriptChange ControllersApiLive::removeScript(const juce::String& name) {
    if (!scripts_.listed || !scripts_.isFactory || !scripts_.discard)
        return scriptChange(ScriptChange::Status::Unavailable);
    const auto file = listedScript(name);
    if (!file)
        return scriptChange(ScriptChange::Status::NotFound, "there is no script " + name);
    if (scripts_.isFactory(*file))
        return scriptChange(ScriptChange::Status::Invalid,
                            "a factory script is switched off, not removed");
    if (scripts_.active && scripts_.unload && scripts_.active() == name)
        scripts_.unload();
    if (!scripts_.discard(*file))
        return scriptChange(ScriptChange::Status::Failed, name + " could not be removed");
    return scriptChange(ScriptChange::Status::Done);
}

// ---------------------------------------------------------------------------
// MIDI learn
// ---------------------------------------------------------------------------

MidiLearnView ControllersApiLive::learn() {
    const auto& coordinator = MidiLearnCoordinator::getInstance();
    MidiLearnView view;
    view.target = coordinator.armedTarget();
    view.learning = view.target.has_value();
    view.name = coordinator.armedDisplayName();
    view.revision = revision_;
    return view;
}

void ControllersApiLive::beginLearn(const ControlTarget& target, const juce::String& name) {
    MidiLearnCoordinator::getInstance().beginLearn(target, name);
}

bool ControllersApiLive::cancelLearn() {
    auto& coordinator = MidiLearnCoordinator::getInstance();
    if (!coordinator.armedTarget())
        return false;
    coordinator.cancelLearn();
    return true;
}

// ---------------------------------------------------------------------------
// What changed behind this object's back
// ---------------------------------------------------------------------------

void ControllersApiLive::controllerRegistryChanged() {
    ++revision_;
}

void ControllersApiLive::bindingRegistryChanged(BindingScope) {
    ++revision_;
}

void ControllersApiLive::midiLearnStateChanged(const ChainNodePath&, int, ControlTarget::Kind,
                                               bool) {
    ++revision_;
}

// A learned binding is saved with the project, and the registry is no undo step: without
// this a mapping made just before closing would be lost without a question.
void ControllersApiLive::midiLearnCompleted(const ChainNodePath&, int, ControlTarget::Kind,
                                            const Binding&) {
    ++revision_;
    projectChanged();
}

void ControllersApiLive::midiLearnCleared(const ChainNodePath&, int, ControlTarget::Kind, int) {
    ++revision_;
    projectChanged();
}

}  // namespace magda
