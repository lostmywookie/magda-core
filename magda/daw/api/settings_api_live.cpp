// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "settings_api_live.hpp"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <utility>

#include "../audio/MidiBridge.hpp"
#include "../audio/io/AudioIOControl.hpp"
#include "../core/TrackManager.hpp"
#include "../engine/AudioEngine.hpp"
#include "../engine/PluginService.hpp"
#include "../media_db/MediaDbContext.hpp"
#include "../media_db/MediaModelDownloader.hpp"
#include "../stem_separation/StemModelDownloader.hpp"

namespace magda {

AudioIOControl* SettingsApiLive::audio() {
    auto* engine = TrackManager::getInstance().getAudioEngine();
    return engine != nullptr ? engine->getAudioIO() : nullptr;
}

// ===========================================================================
// Audio interface
// ===========================================================================

AudioDeviceView SettingsApiLive::audioDevice() {
    AudioDeviceView view;
    auto* io = audio();
    if (io == nullptr)
        return view;

    view.available = true;
    view.backends = io->backendNames();
    view.chosen = io->chosen();
    const juce::String backend(view.chosen.backend);
    view.singleInterface = io->isSingleInterfaceBackend(backend);
    view.inputInterfaces = io->interfaceNames(backend, true);
    view.outputInterfaces = io->interfaceNames(backend, false);
    view.inputChannelNames = io->channelNames(backend, view.chosen.inputInterface, true);
    view.outputChannelNames = io->channelNames(backend, view.chosen.outputInterface, false);
    const auto& config = Config::getInstance();
    view.inputUserNames = config.getChannelNames(view.chosen.inputInterface, true);
    view.outputUserNames = config.getChannelNames(view.chosen.outputInterface, false);

    const auto status = io->status();
    view.open = status.deviceOpen;
    view.openInterface = status.interfaceName;
    view.openSampleRate = status.sampleRate;
    view.openBufferSize = status.bufferSize;
    view.sampleRates = io->availableSampleRates();
    view.bufferSizes = io->availableBufferSizes();
    view.hasControlPanel = io->hasControlPanel();
    view.previewOutputChannel = Config::getInstance().getPreviewOutputChannel();
    return view;
}

juce::StringArray SettingsApiLive::audioInterfaces(const juce::String& backend, bool inputs) {
    auto* io = audio();
    return io != nullptr ? io->interfaceNames(backend, inputs) : juce::StringArray{};
}

juce::String SettingsApiLive::defaultAudioInterface(const juce::String& backend, bool inputs) {
    auto* io = audio();
    return io != nullptr ? io->defaultInterface(backend, inputs) : juce::String{};
}

bool SettingsApiLive::isSingleInterfaceBackend(const juce::String& backend) {
    auto* io = audio();
    return io != nullptr && io->isSingleInterfaceBackend(backend);
}

int SettingsApiLive::audioChannelCount(const juce::String& backend,
                                       const juce::String& interfaceName, bool inputs) {
    auto* io = audio();
    return io != nullptr ? io->channelNames(backend, interfaceName, inputs).size() : 0;
}

juce::String SettingsApiLive::applyAudioDevice(const AudioIOSettings& settings) {
    auto* io = audio();
    return io != nullptr ? io->apply(settings) : juce::String("no audio engine");
}

void SettingsApiLive::setPreviewOutputChannel(int channel) {
    auto& config = Config::getInstance();
    config.setPreviewOutputChannel(channel);
    config.save();
}

bool SettingsApiLive::setAudioChannelName(bool inputs, int firstChannel, bool stereo,
                                          const juce::String& name) {
    auto* io = audio();
    if (io == nullptr)
        return false;
    const auto chosen = io->chosen();
    const juce::String interfaceName(inputs ? chosen.inputInterface : chosen.outputInterface);
    if (interfaceName.isEmpty())
        return false;
    // Saves the config and tells the routing menus, as the rename in Audio Settings does.
    io->setChannelName(interfaceName, inputs, firstChannel, stereo, name);
    return true;
}

bool SettingsApiLive::openAudioControlPanel() {
    auto* io = audio();
    if (io == nullptr || !io->hasControlPanel())
        return false;

    // A modal panel blocks for as long as it is up, so it opens after the reply has gone.
    juce::MessageManager::callAsync([] {
        if (auto* current = audio(); current != nullptr && current->hasControlPanel())
            current->showControlPanel();
    });
    return true;
}

// ===========================================================================
// MIDI ports
// ===========================================================================

MidiPortsView SettingsApiLive::midiPorts() {
    MidiPortsView view;
    const auto& config = Config::getInstance();
    for (const auto& device : juce::MidiInput::getAvailableDevices())
        view.inputs.push_back({device.identifier, device.name, config.isMidiInputActive(device.name)});
    for (const auto& device : juce::MidiOutput::getAvailableDevices())
        view.outputs.push_back({device.identifier, device.name, false});
    if (auto* io = audio())
        view.defaultOutput = io->defaultMidiOutput();
    return view;
}

bool SettingsApiLive::setMidiInputEnabled(const juce::String& id, bool enabled) {
    for (const auto& device : juce::MidiInput::getAvailableDevices()) {
        if (device.identifier != id)
            continue;

        // Config is the choice; JUCE is told about it rather than asked (#2755).
        auto& config = Config::getInstance();
        auto inactive = config.getInactiveMidiInputs();
        std::erase_if(inactive, [&device](const std::string& name) {
            return device.name.equalsIgnoreCase(juce::String(name));
        });
        if (!enabled)
            inactive.push_back(device.name.toStdString());
        config.setInactiveMidiInputs(std::move(inactive));
        config.save();

        if (auto* io = audio())
            io->setMidiInputEnabled(device.identifier, enabled);
        MidiBridge::getInstance().activeInputsChanged();
        return true;
    }
    return false;
}

bool SettingsApiLive::setDefaultMidiOutput(const juce::String& id) {
    auto* io = audio();
    if (io == nullptr)
        return false;

    if (id.isNotEmpty()) {
        const auto devices = juce::MidiOutput::getAvailableDevices();
        const auto known = std::ranges::any_of(
            devices, [&id](const juce::MidiDeviceInfo& device) { return device.identifier == id; });
        if (!known)
            return false;
    }
    io->setDefaultMidiOutput(id);
    // The device manager keeps no output it could not open (another program may hold the port).
    return io->defaultMidiOutput() == id;
}

// ===========================================================================
// Plug-in scan
// ===========================================================================

PluginScanView SettingsApiLive::pluginScan() {
    PluginScanView view;
    auto& service = PluginService::getInstance();
    view.available = service.formats() != nullptr && service.knownList() != nullptr;
    view.pluginCount = service.knownTypes().size();

    {
        const std::scoped_lock lock(scan_->mutex);
        // A scan MAGDA started itself, at startup or from its own window, is running too.
        view.scanning = scan_->running || service.isScanRunning();
        if (scan_->running) {
            view.newOnly = scan_->newOnly;
            view.progress = scan_->progress;
            view.current = scan_->current;
        }
        view.last = scan_->last;
    }

    const auto& config = Config::getInstance();
    view.scanOnStartup = config.getScanPluginsOnStartup();
    view.customPaths = config.getCustomPluginPaths();
    if (view.available) {
        view.systemPaths = service.systemSearchPaths();
        view.excluded = service.excludedPlugins();
    }
    return view;
}

bool SettingsApiLive::startPluginScan(bool newOnly) {
    auto& service = PluginService::getInstance();
    if (service.formats() == nullptr || service.knownList() == nullptr)
        return false;

    std::uint64_t run = 0;
    {
        const std::scoped_lock lock(scan_->mutex);
        if (scan_->running || service.isScanRunning())
            return false;
        run = ++scan_->run;
        scan_->running = true;
        scan_->newOnly = newOnly;
        scan_->progress = newOnly ? std::optional<float>{} : std::optional<float>{0.0f};
        scan_->current = {};
    }

    const auto finished = [state = scan_, run, newOnly](bool success, std::optional<int> added,
                                                        int total,
                                                        const juce::StringArray& failed) {
        const std::scoped_lock lock(state->mutex);
        if (state->run != run || !state->running)
            return;
        state->running = false;
        state->progress.reset();
        state->current = {};
        state->last = PluginScanOutcome{.newOnly = newOnly,
                                        .success = success,
                                        .cancelled = false,
                                        .added = added,
                                        .total = total,
                                        .failed = failed};
    };

    if (newOnly) {
        service.detectNewPlugins(
            [state = scan_, run](PluginScanPhase phase, const juce::String& current) {
                const std::scoped_lock lock(state->mutex);
                if (state->run == run && state->running)
                    state->current = phase == PluginScanPhase::Scanning ? current : juce::String();
            },
            [finished](bool success, int added, int total, const juce::StringArray& failed) {
                finished(success, added, total, failed);
            });
        return true;
    }

    service.setScanCompletionCallback(
        [finished](bool success, int total, const juce::StringArray& failed) {
            finished(success, std::nullopt, total, failed);
        });
    service.startScan([state = scan_, run](float progress, const juce::String& current) {
        const std::scoped_lock lock(state->mutex);
        if (state->run != run || !state->running)
            return;
        state->progress = progress;
        state->current = current;
    });
    return true;
}

void SettingsApiLive::cancelPluginScan() {
    auto& service = PluginService::getInstance();
    {
        // Recorded before the scan is told to stop: stopping reports a failed scan, and a
        // run that is no longer the running one has its report dropped.
        const std::scoped_lock lock(scan_->mutex);
        if (scan_->running) {
            scan_->running = false;
            scan_->progress.reset();
            scan_->current = {};
            scan_->last = PluginScanOutcome{.newOnly = scan_->newOnly,
                                            .success = false,
                                            .cancelled = true,
                                            .added = std::nullopt,
                                            .total = service.knownTypes().size(),
                                            .failed = {}};
        }
    }
    service.abortScan();
}

void SettingsApiLive::setPluginScanOptions(const PluginScanOptions& options) {
    auto& config = Config::getInstance();
    if (options.customPaths)
        config.setCustomPluginPaths(*options.customPaths);
    if (options.scanOnStartup)
        config.setScanPluginsOnStartup(*options.scanOnStartup);
    if (options.customPaths || options.scanOnStartup)
        config.save();

    if (!options.excludedPaths)
        return;

    // A plug-in that stays excluded keeps why it was; one named afresh has no reason to give.
    auto& service = PluginService::getInstance();
    const auto before = service.excludedPlugins();
    std::vector<ExcludedPlugin> excluded;
    for (const auto& path : *options.excludedPaths) {
        const auto known = std::ranges::find(before, path, &ExcludedPlugin::path);
        excluded.push_back(known != before.end() ? *known : ExcludedPlugin{path, "unknown", {}});
    }
    service.setExcludedPlugins(excluded);
}

// ===========================================================================
// Models fetched on request
// ===========================================================================

namespace {

using media::MediaModelDownloader;
using stems::StemModel;
using stems::StemModelDownloader;

/// A downloader and the last thing it reported; it reports on the message thread.
template <typename Downloader> struct ModelDownload {
    template <typename... Args>
    explicit ModelDownload(Args&&... args) : downloader(std::forward<Args>(args)...) {}

    Downloader downloader;
    typename Downloader::Progress last;
};

/// What a download that runs, or the one that ran last, adds to a model's row.
template <typename Phase>
void describeDownload(ModelView& view, bool running, Phase phase, juce::int64 done,
                      juce::int64 total, const juce::String& error) {
    if (running) {
        view.state = phase == Phase::Verifying ? "verifying" : "downloading";
        view.bytesDone = done;
        view.bytesTotal = total > 0 ? total : view.sizeBytes;
    } else if (phase == Phase::Failed) {
        view.state = "failed";
        view.error = error;
    }
}

SettingsApiLive::ModelSource mediaModel(const char* id, MediaModelDownloader::Bundle bundle) {
    const auto state = std::make_shared<ModelDownload<MediaModelDownloader>>(bundle);
    SettingsApiLive::ModelSource source;
    source.id = id;
    source.view = [state, bundle] {
        ModelView view;
        view.name = MediaModelDownloader::displayName(bundle);
        view.purpose = "media";
        view.sizeBytes = MediaModelDownloader::expectedTotalBytes(bundle);
        view.installed = MediaModelDownloader::isInstalled(bundle);
        view.removable = view.installed;
        // The folder is made from UTF-8 bytes, so that is what its text is.
        view.location =
            juce::String::fromUTF8(media::MediaDbContext::modelsDir().string().c_str());
        view.source = MediaModelDownloader::sourceUrl(bundle);
        const auto& last = state->last;
        describeDownload(view, state->downloader.isRunning(), last.phase, last.bytesDoneAll,
                         last.totalBytesAll, last.errorMessage);
        return view;
    };
    source.download = [state](const juce::String&) {
        state->last = {};
        state->last.phase = MediaModelDownloader::Phase::Downloading;
        state->downloader.start(
            [weak = std::weak_ptr(state)](const MediaModelDownloader::Progress& progress) {
                if (const auto alive = weak.lock())
                    alive->last = progress;
            });
        return juce::String();
    };
    source.cancel = [state] { state->downloader.cancel(); };
    source.remove = [state, bundle] {
        state->last = {};
        return MediaModelDownloader::remove(bundle) ? juce::String()
                                                    : juce::String("its files could not be deleted");
    };
    return source;
}

SettingsApiLive::ModelSource stemModel(const char* id, StemModel model) {
    const auto state = std::make_shared<ModelDownload<StemModelDownloader>>(model);
    SettingsApiLive::ModelSource source;
    source.id = id;
    source.view = [state, model] {
        ModelView view;
        view.name = StemModelDownloader::displayName(model);
        view.purpose = "stems";
        view.sizeBytes = StemModelDownloader::expectedTotalBytes(model);
        view.installed = StemModelDownloader::isInstalled(model);
        view.removable = view.installed;
        view.location = StemModelDownloader::modelsDir().getFullPathName();
        view.source = StemModelDownloader::sourceUrl(model);
        const auto& last = state->last;
        describeDownload(view, state->downloader.isRunning(), last.phase, last.bytesDone,
                         last.bytesTotal, last.errorMessage);
        return view;
    };
    source.download = [state](const juce::String&) {
        state->last = {};
        state->last.phase = StemModelDownloader::Phase::Downloading;
        state->downloader.start(
            [weak = std::weak_ptr(state)](const StemModelDownloader::Progress& progress) {
                if (const auto alive = weak.lock())
                    alive->last = progress;
            });
        return juce::String();
    };
    source.cancel = [state] { state->downloader.cancel(); };
    source.remove = [state, model] {
        state->last = {};
        return StemModelDownloader::remove(model) ? juce::String()
                                                  : juce::String("its files could not be deleted");
    };
    return source;
}

bool isOnItsWay(const ModelView& view) {
    return view.state == "downloading" || view.state == "verifying";
}

ModelChange modelChange(ModelChange::Status status, const juce::String& message = {}) {
    return {status, message};
}

}  // namespace

SettingsApiLive::SettingsApiLive() {
    modelSources_.push_back(mediaModel("sample-tagger", MediaModelDownloader::Bundle::SampleTagger));
    modelSources_.push_back(mediaModel("beat-tracker", MediaModelDownloader::Bundle::BeatTracker));
    modelSources_.push_back(stemModel("stems-htdemucs", StemModel::Htdemucs));
    modelSources_.push_back(stemModel("stems-spleeter", StemModel::Spleeter2s));
}

void SettingsApiLive::addModelSource(ModelSource source) {
    removeModelSource(source.id);
    modelSources_.push_back(std::move(source));
}

void SettingsApiLive::removeModelSource(const juce::String& id) {
    std::erase_if(modelSources_, [&id](const ModelSource& source) { return source.id == id; });
}

const SettingsApiLive::ModelSource* SettingsApiLive::modelSource(const juce::String& id) const {
    const auto found = std::ranges::find(modelSources_, id, &ModelSource::id);
    return found != modelSources_.end() ? &*found : nullptr;
}

std::vector<ModelView> SettingsApiLive::models() {
    std::vector<ModelView> views;
    for (const auto& source : modelSources_) {
        auto view = source.view();
        view.id = source.id;
        views.push_back(std::move(view));
    }
    return views;
}

ModelChange SettingsApiLive::downloadModel(const juce::String& id, const juce::String& folder) {
    const auto* source = modelSource(id);
    if (source == nullptr)
        return modelChange(ModelChange::Status::NotFound, "there is no model " + id);
    const auto view = source->view();
    if (isOnItsWay(view) || (view.installed && !view.resumable))
        return modelChange(ModelChange::Status::Unchanged);
    if (folder.isNotEmpty()) {
        if (!view.takesFolder)
            return modelChange(ModelChange::Status::Invalid,
                               view.name + " is kept in a folder of its own");
        if (!juce::File::isAbsolutePath(folder) || !juce::File(folder).isDirectory())
            return modelChange(ModelChange::Status::Invalid, "there is no folder " + folder);
    }
    if (const auto problem = source->download(folder); problem.isNotEmpty())
        return modelChange(ModelChange::Status::Failed, problem);
    return modelChange(ModelChange::Status::Done);
}

ModelChange SettingsApiLive::cancelModelDownload(const juce::String& id) {
    const auto* source = modelSource(id);
    if (source == nullptr)
        return modelChange(ModelChange::Status::NotFound, "there is no model " + id);
    if (!isOnItsWay(source->view()))
        return modelChange(ModelChange::Status::Unchanged);
    source->cancel();
    return modelChange(ModelChange::Status::Done);
}

ModelChange SettingsApiLive::removeModel(const juce::String& id) {
    const auto* source = modelSource(id);
    if (source == nullptr)
        return modelChange(ModelChange::Status::NotFound, "there is no model " + id);
    const auto view = source->view();
    if (isOnItsWay(view))
        return modelChange(ModelChange::Status::Busy,
                           view.name + " is downloading; cancel that first");
    if (!view.installed && !view.resumable)
        return modelChange(ModelChange::Status::Unchanged);
    if (!view.removable)
        return modelChange(ModelChange::Status::Invalid,
                           view.name + " is a file of the user's own; MAGDA does not delete it");
    if (const auto problem = source->remove(); problem.isNotEmpty())
        return modelChange(ModelChange::Status::Failed, problem);
    return modelChange(ModelChange::Status::Done);
}

}  // namespace magda
