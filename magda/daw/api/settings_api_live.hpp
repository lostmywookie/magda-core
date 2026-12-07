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

/// Forwards to the engine's AudioIOControl, to Config and to PluginService.
class SettingsApiLive : public SettingsApi {
  public:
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

    std::shared_ptr<ScanProgress> scan_ = std::make_shared<ScanProgress>();
};

}  // namespace magda
