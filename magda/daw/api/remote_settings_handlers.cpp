// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <optional>
#include <vector>

#include "../engine/PluginScanCoordinator.hpp"
#include "magda_api.hpp"
#include "remote_handler_fields.hpp"
#include "remote_handlers.hpp"
#include "settings_api.hpp"

/**
 * @file
 * @brief What the Settings window decides about the machine: the audio interface, the
 *        MIDI ports and the plug-in scan.
 *
 * None of it is project state, so none of it is undoable and none of it moves the
 * revision. The rules are the Settings window's own, so that a remote front end and
 * the window cannot disagree about what a choice means.
 */

namespace magda::remote::handlers {

namespace {

juce::var stringsJson(const juce::StringArray& strings) {
    juce::Array<juce::var> array;
    for (const auto& string : strings)
        array.add(string);
    return array;
}

juce::var stringsJson(const std::vector<std::string>& strings) {
    juce::Array<juce::var> array;
    for (const auto& string : strings)
        array.add(juce::String(string));
    return array;
}

template <typename Number> juce::var numbersJson(const std::vector<Number>& numbers) {
    juce::Array<juce::var> array;
    for (const auto number : numbers)
        array.add(number);
    return array;
}

bool contains(const std::vector<int>& channels, int channel) {
    return std::ranges::find(channels, channel) != channels.end();
}

juce::var channelsJson(const juce::StringArray& names, const std::vector<int>& enabled,
                       const std::vector<int>& mono, const ChannelNames& user) {
    juce::Array<juce::var> array;
    for (int index = 0; index < names.size(); ++index) {
        auto* channel = new juce::DynamicObject();
        channel->setProperty("index", index);
        channel->setProperty("name", names[index]);
        channel->setProperty("enabled", contains(enabled, index));
        channel->setProperty("mono", contains(mono, index));
        channel->setProperty("userName", juce::String::fromUTF8(user.nameOf(index, false).c_str()));
        channel->setProperty("pairName", juce::String::fromUTF8(user.nameOf(index, true).c_str()));
        array.add(channel);
    }
    return array;
}

juce::var audioDeviceJson(const AudioDeviceView& view) {
    const auto& chosen = view.chosen;
    auto* object = new juce::DynamicObject();
    object->setProperty("available", view.available);
    object->setProperty("backends", stringsJson(view.backends));
    object->setProperty("backend", juce::String(chosen.backend));
    object->setProperty("singleInterface", view.singleInterface);
    object->setProperty("inputInterfaces", stringsJson(view.inputInterfaces));
    object->setProperty("outputInterfaces", stringsJson(view.outputInterfaces));
    object->setProperty("inputInterface", juce::String(chosen.inputInterface));
    object->setProperty("outputInterface", juce::String(chosen.outputInterface));
    object->setProperty("inputChannels",
                        channelsJson(view.inputChannelNames, chosen.inputChannels,
                                     chosen.inputMonoChannels, view.inputUserNames));
    object->setProperty("outputChannels",
                        channelsJson(view.outputChannelNames, chosen.outputChannels,
                                     chosen.outputMonoChannels, view.outputUserNames));
    object->setProperty("sampleRate", chosen.sampleRate);
    object->setProperty("bufferSize", chosen.bufferSize);
    object->setProperty("sampleRates", numbersJson(view.sampleRates));
    object->setProperty("bufferSizes", numbersJson(view.bufferSizes));
    object->setProperty("open", view.open);
    object->setProperty("openInterface", view.openInterface);
    object->setProperty("openSampleRate", view.openSampleRate);
    object->setProperty("openBufferSize", view.openBufferSize);
    object->setProperty("hasControlPanel", view.hasControlPanel);
    object->setProperty("previewOutputChannel", view.previewOutputChannel);
    return object;
}

HandlerResult noAudioEngine() {
    return HandlerResult::fail(ErrorCode::Conflict, "no audio engine is attached");
}

/// Channel indexes as sent, in order and once each.
std::vector<int> channelList(const juce::var& value) {
    std::vector<int> channels;
    if (const auto* array = value.getArray())
        for (const auto& entry : *array)
            channels.push_back(static_cast<int>(entry));
    std::ranges::sort(channels);
    const auto repeated = std::ranges::unique(channels);
    channels.erase(repeated.begin(), repeated.end());
    return channels;
}

void keepOnly(std::vector<int>& channels, const std::vector<int>& among) {
    std::erase_if(channels, [&among](int channel) { return !contains(among, channel); });
}

/// One direction's channels as @p input asks for them, or why it cannot have them.
std::optional<juce::String> readChannels(const juce::var& input, const char* channelsKey,
                                         const char* monoKey, const char* direction, int count,
                                         std::vector<int>& channels, std::vector<int>& mono) {
    if (has(input, channelsKey)) {
        auto asked = channelList(input[channelsKey]);
        if (!asked.empty() && asked.back() >= count)
            return juce::String(direction) + " channel " + juce::String(asked.back()) +
                   " is not on an interface with " + juce::String(count);
        channels = std::move(asked);
    }
    if (has(input, monoKey)) {
        auto asked = channelList(input[monoKey]);
        for (const auto channel : asked)
            if (!contains(channels, channel))
                return juce::String(direction) + " channel " + juce::String(channel) +
                       " is mono but not enabled";
        mono = std::move(asked);
    } else {
        keepOnly(mono, channels);
    }
    return std::nullopt;
}

juce::var midiPortsJson(const MidiPortsView& view) {
    juce::Array<juce::var> inputs;
    for (const auto& port : view.inputs) {
        auto* entry = new juce::DynamicObject();
        entry->setProperty("id", port.id);
        entry->setProperty("name", port.name);
        entry->setProperty("enabled", port.enabled);
        inputs.add(entry);
    }
    juce::Array<juce::var> outputs;
    for (const auto& port : view.outputs) {
        auto* entry = new juce::DynamicObject();
        entry->setProperty("id", port.id);
        entry->setProperty("name", port.name);
        outputs.add(entry);
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("inputs", inputs);
    object->setProperty("outputs", outputs);
    object->setProperty("defaultOutput", view.defaultOutput);
    return object;
}

const char* scanModeName(bool newOnly) {
    return newOnly ? "new" : "all";
}

juce::var pluginScanJson(const PluginScanView& view) {
    auto* object = new juce::DynamicObject();
    object->setProperty("available", view.available);
    object->setProperty("scanning", view.scanning);
    object->setProperty("mode", view.newOnly ? juce::var(scanModeName(*view.newOnly)) : juce::var());
    object->setProperty("progress", view.progress ? juce::var(static_cast<double>(*view.progress))
                                                  : juce::var());
    object->setProperty("current", view.current);
    object->setProperty("currentName", pluginDisplayName(view.current));
    object->setProperty("pluginCount", view.pluginCount);

    if (view.last) {
        auto* last = new juce::DynamicObject();
        last->setProperty("mode", scanModeName(view.last->newOnly));
        last->setProperty("success", view.last->success);
        last->setProperty("cancelled", view.last->cancelled);
        last->setProperty("added", view.last->added ? juce::var(*view.last->added) : juce::var());
        last->setProperty("total", view.last->total);
        last->setProperty("failed", stringsJson(view.last->failed));
        object->setProperty("last", last);
    } else {
        object->setProperty("last", juce::var());
    }

    object->setProperty("scanOnStartup", view.scanOnStartup);
    object->setProperty("customPaths", stringsJson(view.customPaths));
    object->setProperty("systemPaths", stringsJson(view.systemPaths));
    juce::Array<juce::var> excluded;
    for (const auto& plugin : view.excluded) {
        auto* entry = new juce::DynamicObject();
        entry->setProperty("path", plugin.path);
        entry->setProperty("name", pluginDisplayName(plugin.path));
        entry->setProperty("reason", plugin.reason);
        entry->setProperty("timestamp", plugin.timestamp);
        excluded.add(entry);
    }
    object->setProperty("excluded", excluded);
    return object;
}

HandlerResult noPluginList() {
    return HandlerResult::fail(ErrorCode::Conflict, "no plug-in list is attached");
}

}  // namespace

// ===========================================================================
// Audio interface
// ===========================================================================

HandlerResult audioDeviceGet(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(audioDeviceJson(api.settings().audioDevice()));
}

HandlerResult audioDeviceSet(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& settingsApi = api.settings();
    const auto before = settingsApi.audioDevice();
    if (!before.available)
        return noAudioEngine();

    auto settings = before.chosen;
    bool interfacesChanged = false;
    bool outputsNew = false;

    if (has(input, "backend")) {
        const auto backend = input["backend"].toString();
        if (!before.backends.contains(backend))
            return HandlerResult::fail(ErrorCode::ValidationFailed,
                                       "unknown audio backend: " + backend);
        if (backend != juce::String(settings.backend)) {
            // Nothing is carried over: the interfaces and their channels belong to the
            // backend that named them, so the new one opens its own defaults (#2528).
            settings.backend = backend.toStdString();
            settings.outputInterface =
                settingsApi.defaultAudioInterface(backend, false).toStdString();
            settings.inputInterface =
                settingsApi.defaultAudioInterface(backend, true).toStdString();
            settings.inputChannels.clear();
            settings.outputChannels = {0, 1};
            interfacesChanged = true;
        }
    }

    const juce::String backend(settings.backend);
    auto inputInterface = has(input, "inputInterface")
                              ? std::optional(input["inputInterface"].toString())
                              : std::nullopt;
    auto outputInterface = has(input, "outputInterface")
                               ? std::optional(input["outputInterface"].toString())
                               : std::nullopt;
    if (settingsApi.isSingleInterfaceBackend(backend)) {
        if (inputInterface && outputInterface && *inputInterface != *outputInterface)
            return HandlerResult::fail(ErrorCode::ValidationFailed,
                                       backend + " opens one interface for both directions");
        if (inputInterface)
            outputInterface = inputInterface;
        else
            inputInterface = outputInterface;
    }

    const auto choose = [&](const std::optional<juce::String>& name, bool inputs,
                            std::string& chosen) -> std::optional<juce::String> {
        if (!name || *name == juce::String(chosen))
            return std::nullopt;
        // Empty is no interface that way, which is a choice like any other.
        if (name->isNotEmpty() && !settingsApi.audioInterfaces(backend, inputs).contains(*name))
            return juce::String("unknown ") + (inputs ? "input" : "output") +
                   " interface: " + *name;
        chosen = name->toStdString();
        interfacesChanged = true;
        outputsNew = outputsNew || !inputs;
        return std::nullopt;
    };
    if (const auto problem = choose(inputInterface, true, settings.inputInterface))
        return HandlerResult::fail(ErrorCode::ValidationFailed, *problem);
    if (const auto problem = choose(outputInterface, false, settings.outputInterface))
        return HandlerResult::fail(ErrorCode::ValidationFailed, *problem);

    const auto inputCount = settingsApi.audioChannelCount(backend, settings.inputInterface, true);
    const auto outputCount =
        settingsApi.audioChannelCount(backend, settings.outputInterface, false);
    if (interfacesChanged) {
        // Keep the chosen channels the interfaces have. Nothing is opened because an
        // interface advertises it (#2528); only a new output with nothing chosen becomes
        // stereo.
        std::erase_if(settings.inputChannels,
                      [inputCount](int channel) { return channel >= inputCount; });
        std::erase_if(settings.outputChannels,
                      [outputCount](int channel) { return channel >= outputCount; });
        if (outputsNew && settings.outputChannels.empty())
            settings.outputChannels = {0, 1};
    }

    if (const auto problem =
            readChannels(input, "inputChannels", "inputMonoChannels", "input", inputCount,
                         settings.inputChannels, settings.inputMonoChannels))
        return HandlerResult::fail(ErrorCode::ValidationFailed, *problem);
    if (const auto problem =
            readChannels(input, "outputChannels", "outputMonoChannels", "output", outputCount,
                         settings.outputChannels, settings.outputMonoChannels))
        return HandlerResult::fail(ErrorCode::ValidationFailed, *problem);

    settings.sampleRate = readDouble(input, "sampleRate", settings.sampleRate);
    settings.bufferSize = readInt(input, "bufferSize", settings.bufferSize);

    const auto preview = has(input, "previewOutputChannel")
                             ? std::optional(readInt(input, "previewOutputChannel"))
                             : std::nullopt;
    if (preview && (*preview % 2 != 0 || *preview + 1 >= outputCount))
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   "previewOutputChannel is the first channel of an output pair");

    bool changed = false;
    if (settings != before.chosen) {
        if (const auto error = settingsApi.applyAudioDevice(settings); error.isNotEmpty()) {
            // A device can refuse a combination it advertises, and what was open is closed
            // by then. A caller that cannot see the machine is not left with silence.
            const auto reopen = settingsApi.applyAudioDevice(before.chosen);
            return HandlerResult::fail(
                ErrorCode::Conflict,
                "could not open the audio interface: " + error +
                    (reopen.isEmpty() ? juce::String("; the previous choice is open again")
                                      : "; the previous choice did not reopen: " + reopen));
        }
        changed = true;
    }
    if (preview && *preview != before.previewOutputChannel) {
        settingsApi.setPreviewOutputChannel(*preview);
        changed = true;
    }

    const auto after = audioDeviceJson(settingsApi.audioDevice());
    return changed ? HandlerResult::ok(after) : HandlerResult::unchanged(after);
}

HandlerResult audioDeviceOpenControlPanel(MagdaApi& api, const juce::var&, const RequestContext&) {
    auto& settingsApi = api.settings();
    if (!settingsApi.audioDevice().available)
        return noAudioEngine();
    if (!settingsApi.openAudioControlPanel())
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "the open interface's driver has no settings window");

    auto* result = new juce::DynamicObject();
    result->setProperty("accepted", true);
    return HandlerResult::ok(result);
}

HandlerResult audioDeviceSetChannelName(MagdaApi& api, const juce::var& input,
                                        const RequestContext&) {
    auto& settingsApi = api.settings();
    const auto before = settingsApi.audioDevice();
    if (!before.available)
        return noAudioEngine();

    const bool inputs = input["direction"].toString() == "input";
    const bool pair = readBool(input, "pair");
    const int channel = static_cast<int>(input["channel"]);
    const int count = (inputs ? before.inputChannelNames : before.outputChannelNames).size();
    const juce::String interfaceName(inputs ? before.chosen.inputInterface
                                            : before.chosen.outputInterface);
    if (interfaceName.isEmpty())
        return HandlerResult::fail(ErrorCode::Conflict,
                                   inputs ? "no input interface is chosen"
                                          : "no output interface is chosen");
    if (channel + (pair ? 1 : 0) >= count)
        return HandlerResult::fail(ErrorCode::ValidationFailed,
                                   juce::String(pair ? "a pair that starts on channel "
                                                     : "channel ") +
                                       juce::String(channel) + " is not on an interface with " +
                                       juce::String(count));

    const auto name = input["name"].toString().trim();
    const auto& user = inputs ? before.inputUserNames : before.outputUserNames;
    if (juce::String::fromUTF8(user.nameOf(channel, pair).c_str()) == name)
        return HandlerResult::unchanged(audioDeviceJson(before));
    if (!settingsApi.setAudioChannelName(inputs, channel, pair, name))
        return noAudioEngine();
    return HandlerResult::ok(audioDeviceJson(settingsApi.audioDevice()));
}

// ===========================================================================
// MIDI ports
// ===========================================================================

HandlerResult midiPortsGet(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(midiPortsJson(api.settings().midiPorts()));
}

HandlerResult midiPortsSetInputEnabled(MagdaApi& api, const juce::var& input,
                                       const RequestContext&) {
    auto& settingsApi = api.settings();
    const auto id = input["id"].toString();
    const auto enabled = static_cast<bool>(input["enabled"]);

    const auto before = settingsApi.midiPorts();
    const auto port = std::ranges::find(before.inputs, id, &MidiPortView::id);
    if (port == before.inputs.end())
        return HandlerResult::fail(ErrorCode::NotFound, "MIDI input " + id + " not found");
    if (port->enabled == enabled)
        return HandlerResult::unchanged(midiPortsJson(before));

    if (!settingsApi.setMidiInputEnabled(id, enabled))
        return HandlerResult::fail(ErrorCode::NotFound, "MIDI input " + id + " not found");
    return HandlerResult::ok(midiPortsJson(settingsApi.midiPorts()));
}

HandlerResult midiPortsSetDefaultOutput(MagdaApi& api, const juce::var& input,
                                        const RequestContext&) {
    auto& settingsApi = api.settings();
    // Empty is no output, which is a choice like any other.
    const auto id = input["id"].toString();

    const auto before = settingsApi.midiPorts();
    if (id.isNotEmpty() &&
        std::ranges::find(before.outputs, id, &MidiPortView::id) == before.outputs.end())
        return HandlerResult::fail(ErrorCode::NotFound, "MIDI output " + id + " not found");
    if (before.defaultOutput == id)
        return HandlerResult::unchanged(midiPortsJson(before));

    if (!settingsApi.setDefaultMidiOutput(id))
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "could not open the MIDI output " + id +
                                       "; another program may be using it. No output is chosen");
    return HandlerResult::ok(midiPortsJson(settingsApi.midiPorts()));
}

// ===========================================================================
// Plug-in scan
// ===========================================================================

HandlerResult pluginScanGet(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(pluginScanJson(api.settings().pluginScan()));
}

HandlerResult pluginScanStart(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& settingsApi = api.settings();
    const auto before = settingsApi.pluginScan();
    if (!before.available)
        return noPluginList();
    if (before.scanning)
        return HandlerResult::fail(ErrorCode::Conflict, "a plug-in scan is already running");

    if (!settingsApi.startPluginScan(input["mode"].toString() == "new"))
        return HandlerResult::fail(ErrorCode::Conflict, "the plug-in scan did not start");
    return HandlerResult::ok(pluginScanJson(settingsApi.pluginScan()));
}

HandlerResult pluginScanCancel(MagdaApi& api, const juce::var&, const RequestContext&) {
    auto& settingsApi = api.settings();
    const auto before = settingsApi.pluginScan();
    if (!before.scanning)
        return HandlerResult::unchanged(pluginScanJson(before));

    settingsApi.cancelPluginScan();
    return HandlerResult::ok(pluginScanJson(settingsApi.pluginScan()));
}

HandlerResult pluginScanSetOptions(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& settingsApi = api.settings();
    PluginScanOptions options;

    if (has(input, "scanOnStartup"))
        options.scanOnStartup = static_cast<bool>(input["scanOnStartup"]);

    if (has(input, "customPaths")) {
        std::vector<std::string> paths;
        for (const auto& entry : *input["customPaths"].getArray()) {
            const auto path = entry.toString().trim();
            if (!juce::File::isAbsolutePath(path))
                return HandlerResult::fail(ErrorCode::ValidationFailed,
                                           "not an absolute folder path: " + path);
            if (std::ranges::find(paths, path.toStdString()) == paths.end())
                paths.push_back(path.toStdString());
        }
        options.customPaths = std::move(paths);
    }

    if (has(input, "excluded")) {
        juce::StringArray excluded;
        for (const auto& entry : *input["excluded"].getArray())
            excluded.addIfNotAlreadyThere(entry.toString());
        options.excludedPaths = std::move(excluded);
    }

    // The scanner reads the list of what to leave out as it goes.
    if (options.excludedPaths && settingsApi.pluginScan().scanning)
        return HandlerResult::fail(ErrorCode::Conflict,
                                   "the excluded plug-ins cannot change during a scan");

    settingsApi.setPluginScanOptions(options);
    return HandlerResult::ok(pluginScanJson(settingsApi.pluginScan()));
}

// ===========================================================================
// Models fetched on request
// ===========================================================================

namespace {

juce::var modelsJson(SettingsApi& settingsApi) {
    std::vector<juce::var> models;
    for (const auto& model : settingsApi.models()) {
        auto* item = new juce::DynamicObject();
        item->setProperty("id", model.id);
        item->setProperty("name", model.name);
        item->setProperty("purpose", model.purpose);
        // Whole numbers of bytes, past what an integer of the schema holds.
        item->setProperty("sizeBytes", static_cast<double>(model.sizeBytes));
        item->setProperty("installed", model.installed);
        item->setProperty("state", model.state);
        item->setProperty("bytesDone", static_cast<double>(model.bytesDone));
        item->setProperty("bytesTotal", static_cast<double>(model.bytesTotal));
        item->setProperty("location", model.location);
        item->setProperty("source", model.source);
        item->setProperty("error", model.error);
        item->setProperty("resumable", model.resumable);
        item->setProperty("removable", model.removable);
        item->setProperty("takesFolder", model.takesFolder);
        models.emplace_back(item);
    }
    auto* object = new juce::DynamicObject();
    object->setProperty("models", toJsonArray(models));
    return juce::var(object);
}

/// The answer to a request about a model: the list, or why nothing changed.
HandlerResult modelAnswer(SettingsApi& settingsApi, const ModelChange& change) {
    switch (change.status) {
        case ModelChange::Status::NotFound:
            return HandlerResult::fail(ErrorCode::NotFound, change.message);
        case ModelChange::Status::Busy:
            return HandlerResult::fail(ErrorCode::Conflict, change.message);
        case ModelChange::Status::Invalid:
            return HandlerResult::fail(ErrorCode::ValidationFailed, change.message);
        case ModelChange::Status::Failed:
            return HandlerResult::fail(ErrorCode::InternalError, change.message);
        case ModelChange::Status::Unchanged:
            return HandlerResult::unchanged(modelsJson(settingsApi));
        case ModelChange::Status::Done:
            break;
    }
    return HandlerResult::ok(modelsJson(settingsApi));
}

}  // namespace

HandlerResult modelsList(MagdaApi& api, const juce::var&, const RequestContext&) {
    return HandlerResult::ok(modelsJson(api.settings()));
}

HandlerResult modelsDownload(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& settingsApi = api.settings();
    return modelAnswer(settingsApi, settingsApi.downloadModel(input["id"].toString(),
                                                              input["folder"].toString().trim()));
}

HandlerResult modelsCancel(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& settingsApi = api.settings();
    return modelAnswer(settingsApi, settingsApi.cancelModelDownload(input["id"].toString()));
}

HandlerResult modelsRemove(MagdaApi& api, const juce::var& input, const RequestContext&) {
    auto& settingsApi = api.settings();
    return modelAnswer(settingsApi, settingsApi.removeModel(input["id"].toString()));
}

}  // namespace magda::remote::handlers
