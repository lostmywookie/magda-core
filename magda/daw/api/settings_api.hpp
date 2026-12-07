// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <optional>
#include <string>
#include <vector>

#include "../core/ChannelNames.hpp"
#include "../core/Config.hpp"
#include "../engine/PluginExclusions.hpp"

namespace magda {

/** @brief The audio interface as Audio Settings shows it: the choice, and what it may become. */
struct AudioDeviceView {
    /// False with no engine attached; nothing else is filled in then.
    bool available = false;

    juce::StringArray backends;
    /// What is chosen, which is what opens: an interface chosen with no channels stays chosen.
    AudioIOSettings chosen;
    /// The chosen backend names one interface for both directions, as ASIO does.
    bool singleInterface = false;
    juce::StringArray inputInterfaces;
    juce::StringArray outputInterfaces;
    /// Every channel the chosen interfaces have, by the driver's own names.
    juce::StringArray inputChannelNames;
    juce::StringArray outputChannelNames;
    /// What the user calls them (#2259): a channel on its own, a pair by its first channel.
    ChannelNames inputUserNames;
    ChannelNames outputUserNames;

    /// What the interface is doing right now; all empty when nothing is open.
    bool open = false;
    juce::String openInterface;
    double openSampleRate = 0.0;
    int openBufferSize = 0;
    std::vector<double> sampleRates;
    std::vector<int> bufferSizes;

    /// The driver has a settings window of its own, as ASIO drivers do.
    bool hasControlPanel = false;
    /// First channel of the output pair file previews play through.
    int previewOutputChannel = 0;
};

struct MidiPortView {
    juce::String id;
    juce::String name;
    /// Inputs only: whether MAGDA listens to it.
    bool enabled = false;
};

struct MidiPortsView {
    std::vector<MidiPortView> inputs;
    std::vector<MidiPortView> outputs;
    /// Identifier of the default output; empty for none.
    juce::String defaultOutput;
};

/** @brief How the last plug-in scan this API started ended. */
struct PluginScanOutcome {
    bool newOnly = false;
    bool success = false;
    bool cancelled = false;
    /// What the scan added; nothing for a full rescan, which replaces the list.
    std::optional<int> added;
    int total = 0;
    juce::StringArray failed;
};

struct PluginScanView {
    /// False with no plug-in list attached, when nothing can be scanned.
    bool available = false;
    bool scanning = false;
    /// The running scan, when this API started it.
    std::optional<bool> newOnly;
    /// 0..1, or nothing while the scan cannot say.
    std::optional<float> progress;
    juce::String current;

    int pluginCount = 0;
    std::optional<PluginScanOutcome> last;

    bool scanOnStartup = false;
    std::vector<std::string> customPaths;
    std::vector<std::string> systemPaths;
    std::vector<ExcludedPlugin> excluded;
};

struct PluginScanOptions {
    std::optional<bool> scanOnStartup;
    std::optional<std::vector<std::string>> customPaths;
    /// The plug-ins left excluded; one not excluded before is excluded by this.
    std::optional<juce::StringArray> excludedPaths;
};

/**
 * @brief What the Settings window decides about this machine rather than about a project.
 *
 * The audio interface, the MIDI ports and the plug-in scan. None of it is project state:
 * nothing here is undoable and nothing here moves the project revision.
 */
class SettingsApi {
  public:
    virtual ~SettingsApi() = default;

    // ===== Audio interface =====

    virtual AudioDeviceView audioDevice() = 0;
    virtual juce::StringArray audioInterfaces(const juce::String& backend, bool inputs) = 0;
    virtual juce::String defaultAudioInterface(const juce::String& backend, bool inputs) = 0;
    virtual bool isSingleInterfaceBackend(const juce::String& backend) = 0;
    virtual int audioChannelCount(const juce::String& backend, const juce::String& interfaceName,
                                  bool inputs) = 0;

    /** @brief Open exactly @p settings and keep them as the choice; returns the open error. */
    virtual juce::String applyAudioDevice(const AudioIOSettings& settings) = 0;

    virtual void setPreviewOutputChannel(int channel) = 0;

    /**
     * @brief Name a channel of the chosen interface, or the pair it starts; empty clears.
     *
     * The name stays with that interface while another one is chosen. False when no
     * interface is chosen that way.
     */
    virtual bool setAudioChannelName(bool inputs, int firstChannel, bool stereo,
                                     const juce::String& name) = 0;

    /** @brief Show the driver's own settings window. False when it has none. */
    virtual bool openAudioControlPanel() = 0;

    // ===== MIDI ports =====

    virtual MidiPortsView midiPorts() = 0;

    /** @brief False when no input has @p id. */
    virtual bool setMidiInputEnabled(const juce::String& id, bool enabled) = 0;

    /** @brief Empty @p id means no output. False when no output has @p id. */
    virtual bool setDefaultMidiOutput(const juce::String& id) = 0;

    // ===== Plug-in scan =====

    virtual PluginScanView pluginScan() = 0;

    /** @brief Rescan everything, or only what is installed but not known. False if one is running. */
    virtual bool startPluginScan(bool newOnly) = 0;
    virtual void cancelPluginScan() = 0;
    virtual void setPluginScanOptions(const PluginScanOptions& options) = 0;
};

}  // namespace magda
