// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <optional>
#include <vector>

#include "../core/DeviceInfo.hpp"
#include "../core/MacroInfo.hpp"
#include "../core/ModInfo.hpp"
#include "../core/RackInfo.hpp"
#include "../core/TrackInfo.hpp"
#include "controllers_api.hpp"
#include "device_api.hpp"
#include "magda_api.hpp"
#include "remote_handler_fields.hpp"
#include "remote_handlers.hpp"
#include "track_api.hpp"

/**
 * @file
 * @brief Hardware controllers, their bindings, and MIDI learn.
 *
 * None of this is an undo step in the window, so these are control operations. Controllers
 * and the bindings their profiles bring belong to the computer (the `settings` scope); a
 * learned binding is saved with the project (the `edit` scope). There is no event topic:
 * every answer carries a revision that moves when a controller or a binding changes, and a
 * client that armed a learn reads `midiLearn.get` until `learning` is false.
 */

namespace magda::remote::handlers {

namespace {

juce::var targetJson(MagdaApi& api, const ControlTarget& target) {
    AutomationTargetDto dto;
    dto.kind = toString(target.kind);
    if (!target.isEditScoped())
        dto.devicePath = makeDevicePathDto(target.devicePath);
    dto.parameterIndex = target.paramIndex;
    dto.modId = target.modId;
    dto.modParameterIndex = target.modParamIndex;
    dto.sendBusIndex = target.sendBusIndex;
    auto json = toJson(dto);

    // A send is known to a client by its id (sends.list), not by the bus it goes through.
    if (target.kind == ControlTarget::Kind::SendLevel)
        if (const auto* track = api.tracks().getTrack(target.devicePath.trackId))
            for (const auto& send : track->sends)
                if (send.busIndex == target.sendBusIndex)
                    json.getDynamicObject()->setProperty("sendId", trackSendId(track->id, send));
    return json;
}

/// "Bass › Reverb › Mix": what a person would call the target, as far as the project tells.
juce::String targetLabel(MagdaApi& api, const ControlTarget& target) {
    if (target.kind == ControlTarget::Kind::Tempo)
        return "Tempo";

    const auto* track = api.tracks().getTrack(target.devicePath.trackId);
    if (track == nullptr)
        return {};
    juce::StringArray parts;
    parts.add(track->name);

    const MacroArray* macros = nullptr;
    const ModArray* mods = nullptr;
    switch (target.devicePath.getType()) {
        case ChainNodeType::Track:
            macros = &track->macros;
            mods = &track->mods;
            break;
        case ChainNodeType::Rack:
            if (const auto* rack = api.tracks().getRackByPath(target.devicePath)) {
                parts.add(rack->name.isNotEmpty() ? rack->name : juce::String("Rack"));
                macros = &rack->macros;
                mods = &rack->mods;
            }
            break;
        case ChainNodeType::TopLevelDevice:
        case ChainNodeType::Device:
            if (const auto* device = api.devices().getDevice(target.devicePath)) {
                parts.add(device->name);
                macros = &device->macros;
                mods = &device->mods;
            }
            break;
        default:
            break;
    }

    switch (target.kind) {
        case ControlTarget::Kind::TrackVolume:
            parts.add("Volume");
            break;
        case ControlTarget::Kind::TrackPan:
            parts.add("Pan");
            break;
        case ControlTarget::Kind::SendLevel:
            parts.add("Send " + juce::String(target.sendBusIndex + 1));
            break;
        case ControlTarget::Kind::RackChainSelector:
            parts.add("Chain selector");
            break;
        case ControlTarget::Kind::PluginParam: {
            juce::String name = "Parameter " + juce::String(target.paramIndex + 1);
            for (const auto& parameter : api.devices().getDeviceParameters(target.devicePath))
                if (parameter.index == target.paramIndex)
                    name = parameter.name;
            parts.add(name);
            break;
        }
        case ControlTarget::Kind::DeviceMacro: {
            juce::String name = "Macro " + juce::String(target.paramIndex + 1);
            if (macros != nullptr && target.paramIndex >= 0 &&
                static_cast<std::size_t>(target.paramIndex) < macros->size() &&
                (*macros)[static_cast<std::size_t>(target.paramIndex)].name.isNotEmpty())
                name = (*macros)[static_cast<std::size_t>(target.paramIndex)].name;
            parts.add(name);
            break;
        }
        case ControlTarget::Kind::ModParam: {
            juce::String name = "Modulator";
            if (mods != nullptr)
                for (const auto& mod : *mods)
                    if (mod.id == target.modId && mod.name.isNotEmpty())
                        name = mod.name;
            parts.add(name + " rate");
            break;
        }
        case ControlTarget::Kind::Tempo:
            break;
    }
    return parts.joinIntoString(juce::String::fromUTF8(" \xe2\x80\xba "));
}

juce::var controllersJson(const ControllersView& view) {
    std::vector<juce::var> controllers;
    for (const auto& controller : view.controllers) {
        auto* item = new juce::DynamicObject();
        item->setProperty("id", controller.id);
        item->setProperty("name", controller.name);
        item->setProperty("vendor", controller.vendor);
        item->setProperty("profileId", controller.profileId);
        item->setProperty("inputPort", controller.inputPort);
        item->setProperty("inputPortName", controller.inputPortName);
        item->setProperty("enabled", controller.enabled);
        item->setProperty("connected", controller.connected);
        item->setProperty("bindingCount", controller.bindings);
        controllers.emplace_back(item);
    }
    std::vector<juce::var> profiles;
    for (const auto& profile : view.profiles) {
        auto* item = new juce::DynamicObject();
        item->setProperty("id", profile.id);
        item->setProperty("vendor", profile.vendor);
        item->setProperty("name", profile.name);
        item->setProperty("controlCount", profile.controls);
        profiles.emplace_back(item);
    }
    std::vector<juce::var> inputs;
    for (const auto& input : view.inputs) {
        auto* item = new juce::DynamicObject();
        item->setProperty("id", input.id);
        item->setProperty("name", input.name);
        inputs.emplace_back(item);
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("controllers", toJsonArray(controllers));
    object->setProperty("profiles", toJsonArray(profiles));
    object->setProperty("inputs", toJsonArray(inputs));
    object->setProperty("revision", static_cast<juce::int64>(view.revision));
    object->setProperty("profilesFolder", view.profilesFolder);
    return juce::var(object);
}

juce::var bindingsJson(MagdaApi& api, const BindingsView& view) {
    std::vector<juce::var> bindings;
    for (const auto& binding : view.bindings) {
        auto* source = new juce::DynamicObject();
        source->setProperty("kind", binding.osc ? "osc" : "midi");
        source->setProperty("port", binding.port);
        source->setProperty("controllerId", binding.controllerId);
        source->setProperty("controllerName", binding.controllerName);
        source->setProperty("message", binding.message);
        source->setProperty("channel", binding.channel);
        source->setProperty("number", binding.number);
        source->setProperty("oscAddress", binding.oscAddress);
        source->setProperty("oscArgIndex", binding.oscArgIndex);

        auto* item = new juce::DynamicObject();
        item->setProperty("id", binding.id);
        item->setProperty("scope", binding.project ? "project" : "global");
        item->setProperty("source", juce::var(source));
        item->setProperty("targetKind", binding.targetKind);
        item->setProperty("targetName", binding.targetName);
        item->setProperty("target",
                          binding.target ? targetJson(api, *binding.target) : juce::var());
        item->setProperty("label", binding.target ? targetLabel(api, *binding.target)
                                                  : juce::String());
        item->setProperty("mode", binding.mode);
        item->setProperty("min", binding.min);
        item->setProperty("max", binding.max);
        item->setProperty("curve", binding.curve);
        bindings.emplace_back(item);
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("bindings", toJsonArray(bindings));
    object->setProperty("revision", static_cast<juce::int64>(view.revision));
    return juce::var(object);
}

juce::var learnJson(MagdaApi& api, const MidiLearnView& view) {
    auto* object = new juce::DynamicObject();
    object->setProperty("learning", view.learning);
    object->setProperty("target", view.target ? targetJson(api, *view.target) : juce::var());
    object->setProperty("name", view.name);
    object->setProperty("label", view.target ? targetLabel(api, *view.target) : juce::String());
    object->setProperty("revision", static_cast<juce::int64>(view.revision));
    return juce::var(object);
}

juce::var portsJson(const std::vector<ControllerPortView>& ports) {
    std::vector<juce::var> items;
    for (const auto& port : ports) {
        auto* item = new juce::DynamicObject();
        item->setProperty("id", port.id);
        item->setProperty("name", port.name);
        items.emplace_back(item);
    }
    return toJsonArray(items);
}

juce::var scriptsJson(const ControllerScriptsView& view) {
    std::vector<juce::var> scripts;
    for (const auto& script : view.scripts) {
        auto* item = new juce::DynamicObject();
        item->setProperty("name", script.name);
        item->setProperty("factory", script.factory);
        item->setProperty("active", script.active);
        item->setProperty("midiOutputPort", script.midiOutputPort);
        item->setProperty("dawInputPort", script.dawInputPort);
        scripts.emplace_back(item);
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("available", view.available);
    object->setProperty("scripts", toJsonArray(scripts));
    object->setProperty("offered", juce::var(view.offered));
    object->setProperty("folder", view.folder);
    object->setProperty("active", view.active);
    object->setProperty("error", view.error);
    object->setProperty("inputs", portsJson(view.inputs));
    object->setProperty("outputs", portsJson(view.outputs));
    return juce::var(object);
}

/// The answer to a change of the scripts: the list, or why nothing changed.
HandlerResult scriptAnswer(MagdaApi& api, const ScriptChange& change) {
    switch (change.status) {
        case ScriptChange::Status::Unavailable:
            return HandlerResult::fail(ErrorCode::Conflict,
                                       "this MAGDA runs no controller scripts");
        case ScriptChange::Status::NotFound:
            return HandlerResult::fail(ErrorCode::NotFound, change.message);
        case ScriptChange::Status::Invalid:
            return HandlerResult::fail(ErrorCode::ValidationFailed, change.message);
        case ScriptChange::Status::Exists:
            return HandlerResult::fail(ErrorCode::Conflict,
                                       change.message + "; explicitly allow overwrite");
        case ScriptChange::Status::Failed:
            return HandlerResult::fail(ErrorCode::InternalError, change.message);
        case ScriptChange::Status::Unchanged:
            return HandlerResult::unchanged(scriptsJson(api.controllers().scripts()));
        case ScriptChange::Status::Done:
            break;
    }
    return HandlerResult::ok(scriptsJson(api.controllers().scripts()));
}

/// The target of a request, or why it will not do.
std::optional<ControlTarget> readTarget(MagdaApi& api, const juce::var& input,
                                        std::optional<HandlerResult>& refusal) {
    auto json = input["target"];
    // A send is named by its id, as sends.list gives it: the bus it goes through is
    // MAGDA's own business (#2837) and is looked up here.
    if (has(json, "sendId")) {
        const auto path = toChainNodePath(devicePathFromJson(json["devicePath"]));
        const auto* track = path ? api.tracks().getTrack(path->trackId) : nullptr;
        const auto sendId = json["sendId"].toString();
        std::optional<int> bus;
        if (track != nullptr)
            for (const auto& send : track->sends)
                if (trackSendId(track->id, send) == sendId)
                    bus = send.busIndex;
        if (!bus) {
            refusal = HandlerResult::fail(ErrorCode::NotFound, "the track has no such send");
            return std::nullopt;
        }
        json = json.clone();
        json.getDynamicObject()->removeProperty("sendId");
        json.getDynamicObject()->setProperty("sendBusIndex", *bus);
    }
    const auto target = controlTargetFromJson(json);
    if (!target) {
        refusal = HandlerResult::fail(ErrorCode::ValidationFailed,
                                      "the target is not one a controller can drive");
        return std::nullopt;
    }
    if (!controlTargetResolves(api, *target)) {
        refusal = HandlerResult::fail(ErrorCode::NotFound,
                                      "the target names something the project does not have");
        return std::nullopt;
    }
    return target;
}

}  // namespace

HandlerResult controllersList(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(controllersJson(api.controllers().controllers()));
}

HandlerResult controllersAdd(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& controllers = api.controllers();
    juce::String id;
    const auto problem = controllers.addController(input["profileId"].toString().trim(),
                                                   input["inputPort"].toString(), id);
    if (problem.isNotEmpty())
        return HandlerResult::fail(ErrorCode::NotFound, problem);
    auto result = controllersJson(controllers.controllers());
    result.getDynamicObject()->setProperty("id", id);
    return HandlerResult::ok(result);
}

HandlerResult controllersUpdate(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& controllers = api.controllers();
    std::optional<juce::String> port;
    if (has(input, "inputPort"))
        port = input["inputPort"].toString();
    std::optional<bool> enabled;
    if (has(input, "enabled"))
        enabled = readBool(input, "enabled");
    if (!port && !enabled)
        return HandlerResult::fail(ErrorCode::ValidationFailed, "there is nothing to change");
    const auto problem = controllers.updateController(input["id"].toString(), port, enabled);
    if (problem.isNotEmpty())
        return HandlerResult::fail(ErrorCode::NotFound, problem);
    return HandlerResult::ok(controllersJson(controllers.controllers()));
}

HandlerResult controllersRemove(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& controllers = api.controllers();
    const auto id = input["id"].toString();
    if (!controllers.removeController(id))
        return HandlerResult::fail(ErrorCode::NotFound, "there is no controller " + id);
    return HandlerResult::ok(controllersJson(controllers.controllers()));
}

HandlerResult controllersImportProfile(MagdaApi& api, const juce::var& input,
                                       const RequestContext&) {
    const auto path = input["path"].toString();
    if (!juce::File::isAbsolutePath(path))
        return HandlerResult::fail(ErrorCode::ValidationFailed, "the path is not absolute");
    auto& controllers = api.controllers();
    const auto imported =
        controllers.importProfile(juce::File(path), readBool(input, "overwrite"));
    switch (imported.status) {
        case ProfileImport::Status::NotFound:
            return HandlerResult::fail(ErrorCode::NotFound, imported.message);
        case ProfileImport::Status::Invalid:
            return HandlerResult::fail(ErrorCode::ValidationFailed, imported.message);
        case ProfileImport::Status::Exists:
            return HandlerResult::fail(ErrorCode::Conflict,
                                       imported.message + "; explicitly allow overwrite");
        case ProfileImport::Status::Failed:
            return HandlerResult::fail(ErrorCode::InternalError, imported.message);
        case ProfileImport::Status::Imported:
            break;
    }
    auto result = controllersJson(controllers.controllers());
    result.getDynamicObject()->setProperty("profileId", imported.profileId);
    return HandlerResult::ok(result);
}

HandlerResult controllerScriptsList(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(scriptsJson(api.controllers().scripts()));
}

HandlerResult controllerScriptsActivate(MagdaApi& api, const juce::var& input,
                                        const RequestContext&) {
    return scriptAnswer(api, api.controllers().activateScript(input["name"].toString()));
}

HandlerResult controllerScriptsDeactivate(MagdaApi& api, const juce::var&, const RequestContext&) {
    return scriptAnswer(api, api.controllers().deactivateScript());
}

HandlerResult controllerScriptsReload(MagdaApi& api, const juce::var&, const RequestContext&) {
    return scriptAnswer(api, api.controllers().reloadScript());
}

HandlerResult controllerScriptsSetPorts(MagdaApi& api, const juce::var& input,
                                        const RequestContext&) {
    std::optional<juce::String> output;
    if (has(input, "midiOutputPort"))
        output = input["midiOutputPort"].toString();
    std::optional<juce::String> inputPort;
    if (has(input, "dawInputPort"))
        inputPort = input["dawInputPort"].toString();
    if (!output && !inputPort)
        return HandlerResult::fail(ErrorCode::ValidationFailed, "there is nothing to change");
    return scriptAnswer(
        api, api.controllers().setScriptPorts(input["name"].toString(), output, inputPort));
}

HandlerResult controllerScriptsImport(MagdaApi& api, const juce::var& input,
                                      const RequestContext&) {
    const auto path = input["path"].toString();
    if (!juce::File::isAbsolutePath(path))
        return HandlerResult::fail(ErrorCode::ValidationFailed, "the path is not absolute");
    return scriptAnswer(
        api, api.controllers().importScript(juce::File(path), readBool(input, "overwrite")));
}

HandlerResult controllerScriptsSetFactoryEnabled(MagdaApi& api, const juce::var& input,
                                                 const RequestContext&) {
    return scriptAnswer(api, api.controllers().setFactoryScriptEnabled(
                                 input["name"].toString(), readBool(input, "enabled")));
}

HandlerResult controllerScriptsRemove(MagdaApi& api, const juce::var& input,
                                      const RequestContext&) {
    return scriptAnswer(api, api.controllers().removeScript(input["name"].toString()));
}

HandlerResult bindingsList(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(bindingsJson(api, api.controllers().bindings()));
}

HandlerResult bindingsRemove(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& controllers = api.controllers();
    const auto id = input["id"].toString();
    if (!controllers.removeBinding(id))
        return HandlerResult::fail(ErrorCode::NotFound, "there is no binding " + id);
    return HandlerResult::ok(bindingsJson(api, controllers.bindings()));
}

HandlerResult bindingsUpdate(MagdaApi& api, const juce::var& input, const RequestContext&) {
    BindingEdit edit;
    if (has(input, "mode"))
        edit.mode = input["mode"].toString();
    if (has(input, "min"))
        edit.min = static_cast<float>(readDouble(input, "min"));
    if (has(input, "max"))
        edit.max = static_cast<float>(readDouble(input, "max"));
    if (has(input, "curve"))
        edit.curve = input["curve"].toString();
    if (!edit.mode && !edit.min && !edit.max && !edit.curve)
        return HandlerResult::fail(ErrorCode::ValidationFailed, "there is nothing to change");

    auto& controllers = api.controllers();
    const auto id = input["id"].toString();
    const auto status = controllers.updateBinding(id, edit);
    if (status == BindingUpdateStatus::NotFound)
        return HandlerResult::fail(ErrorCode::NotFound, "there is no binding " + id);
    if (status == BindingUpdateStatus::OfProfile)
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "it is a rule of its controller's profile");
    const auto result = bindingsJson(api, controllers.bindings());
    return status == BindingUpdateStatus::Updated ? HandlerResult::ok(result)
                                                  : HandlerResult::unchanged(result);
}

HandlerResult bindingsClear(MagdaApi& api, const juce::var& input, const RequestContext&) {
    std::optional<HandlerResult> refusal;
    const auto target = readTarget(api, input, refusal);
    if (!target)
        return *refusal;
    auto& controllers = api.controllers();
    const int removed = controllers.clearBindings(*target);
    auto result = bindingsJson(api, controllers.bindings());
    result.getDynamicObject()->setProperty("removed", removed);
    return removed > 0 ? HandlerResult::ok(result) : HandlerResult::unchanged(result);
}

HandlerResult midiLearnGet(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(learnJson(api, api.controllers().learn()));
}

HandlerResult midiLearnBegin(MagdaApi& api, const juce::var& input, const RequestContext&) {
    std::optional<HandlerResult> refusal;
    const auto target = readTarget(api, input, refusal);
    if (!target)
        return *refusal;
    auto& controllers = api.controllers();
    auto name = input["name"].toString().trim();
    if (name.isEmpty())
        name = targetLabel(api, *target);
    controllers.beginLearn(*target, name);
    return HandlerResult::ok(learnJson(api, controllers.learn()));
}

HandlerResult midiLearnCancel(MagdaApi& api, const juce::var&, const RequestContext&) {
    auto& controllers = api.controllers();
    const bool stopped = controllers.cancelLearn();
    const auto result = learnJson(api, controllers.learn());
    return stopped ? HandlerResult::ok(result) : HandlerResult::unchanged(result);
}

}  // namespace magda::remote::handlers
