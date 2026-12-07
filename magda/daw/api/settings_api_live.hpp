// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "settings_api.hpp"

namespace magda {

class AudioIOControl;

/// Forwards to the engine's AudioIOControl, to Config, to PluginService and to the models' downloaders.
class SettingsApiLive : public SettingsApi {
  public:
    /**
     * @brief One model and the downloader behind it. Message thread.
     *
     * The media and stem models are this library's own. The assistant's model, the
     * command model and the speech model belong to libraries above it, and the
     * application adds those.
     */
    struct ModelSource {
        juce::String id;
        /// Everything but the id.
        std::function<ModelView()> view;
        /// Starts or goes on; @p folder is empty for the model's own. Returns what is wrong.
        std::function<juce::String(const juce::String& folder)> download;
        std::function<void()> cancel;
        /// Deletes what is on disk. Returns what is wrong.
        std::function<juce::String()> remove;
    };

    /// With the media and stem models.
    SettingsApiLive();

    /// Adds a model, in place of one of that id.
    void addModelSource(ModelSource source);
    void removeModelSource(const juce::String& id);
    /// Replace every model (a test has none of the real ones).
    void setModelSources(std::vector<ModelSource> sources) {
        modelSources_ = std::move(sources);
    }

    AudioDeviceView audioDevice() override;
    juce::StringArray audioInterfaces(const juce::String& backend, bool inputs) override;
    juce::String defaultAudioInterface(const juce::String& backend, bool inputs) override;
    bool isSingleInterfaceBackend(const juce::String& backend) override;
    int audioChannelCount(const juce::String& backend, const juce::String& interfaceName,
                          bool inputs) override;
    juce::String applyAudioDevice(const AudioIOSettings& settings) override;
    void setPreviewOutputChannel(int channel) override;
    bool setAudioChannelName(bool inputs, int firstChannel, bool stereo,
                             const juce::String& name) override;
    bool openAudioControlPanel() override;

    MidiPortsView midiPorts() override;
    bool setMidiInputEnabled(const juce::String& id, bool enabled) override;
    bool setDefaultMidiOutput(const juce::String& id) override;

    PluginScanView pluginScan() override;
    bool startPluginScan(bool newOnly) override;
    void cancelPluginScan() override;
    void setPluginScanOptions(const PluginScanOptions& options) override;

    std::vector<ModelView> models() override;
    ModelChange downloadModel(const juce::String& id, const juce::String& folder) override;
    ModelChange cancelModelDownload(const juce::String& id) override;
    ModelChange removeModel(const juce::String& id) override;

  private:
    /**
     * @brief What the scan this object started has reported.
     *
     * The scanner reports from its workers' threads, and outlives a request, so the
     * callbacks hold this rather than the object.
     */
    struct ScanProgress {
        std::mutex mutex;
        /// Which start the callbacks belong to; a cancelled run's late report is dropped.
        std::uint64_t run = 0;
        bool running = false;
        bool newOnly = false;
        std::optional<float> progress;
        juce::String current;
        std::optional<PluginScanOutcome> last;
    };

    static AudioIOControl* audio();
    const ModelSource* modelSource(const juce::String& id) const;

    std::vector<ModelSource> modelSources_;

    std::shared_ptr<ScanProgress> scan_ = std::make_shared<ScanProgress>();
};

}  // namespace magda
