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

juce::var targetJson(const ControlTarget& target) {
    AutomationTargetDto dto;
    dto.kind = toString(target.kind);
    if (!target.isEditScoped())
        dto.devicePath = makeDevicePathDto(target.devicePath);
    dto.parameterIndex = target.paramIndex;
    dto.modId = target.modId;
    dto.modParameterIndex = target.modParamIndex;
    dto.sendBusIndex = target.sendBusIndex;
    return toJson(dto);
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
        item->setProperty("target", binding.target ? targetJson(*binding.target) : juce::var());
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
    object->setProperty("target", view.target ? targetJson(*view.target) : juce::var());
    object->setProperty("name", view.name);
    object->setProperty("label", view.target ? targetLabel(api, *view.target) : juce::String());
    object->setProperty("revision", static_cast<juce::int64>(view.revision));
    return juce::var(object);
}

/// The target of a request, or why it will not do.
std::optional<ControlTarget> readTarget(MagdaApi& api, const juce::var& input,
                                        std::optional<HandlerResult>& refusal) {
    const auto target = controlTargetFromJson(input["target"]);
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
    // The learn session keeps a path and one index: a send's bus would be lost on the way.
    if (target->kind == ControlTarget::Kind::SendLevel)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "a send level cannot be learned in this MAGDA");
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
