// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <utility>
#include <vector>

#include "../core/controllers/BindingRegistry.hpp"
#include "../core/controllers/ControllerRegistry.hpp"
#include "../core/controllers/MidiLearnCoordinator.hpp"
#include "controllers_api.hpp"

namespace magda {

/**
 * @brief Forwards to ControllerRegistry, BindingRegistry, ControllerProfileRegistry and
 *        MidiLearnCoordinator, with the rules of the settings' Controllers page.
 *
 * Call on the message thread, as the registries ask.
 */
class ControllersApiLive : public ControllersApi,
                           private ControllerRegistryListener,
                           private BindingRegistryListener,
                           private MidiLearnCoordinatorListener {
  public:
    ControllersApiLive();
    ~ControllersApiLive() override;

    ControllersView controllers() override;
    juce::String addController(const juce::String& profileId, const juce::String& inputPort,
                               juce::String& newId) override;
    juce::String updateController(const juce::String& id,
                                  const std::optional<juce::String>& inputPort,
                                  const std::optional<bool>& enabled) override;
    bool removeController(const juce::String& id) override;
    ProfileImport importProfile(const juce::File& file, bool overwrite) override;

    BindingsView bindings() override;
    bool removeBinding(const juce::String& id) override;
    BindingUpdateStatus updateBinding(const juce::String& id, const BindingEdit& edit) override;
    int clearBindings(const ControlTarget& target) override;

    ControllerScriptsView scripts() override;
    ScriptChange activateScript(const juce::String& name) override;
    ScriptChange deactivateScript() override;
    ScriptChange reloadScript() override;
    ScriptChange setScriptPorts(const juce::String& name,
                                const std::optional<juce::String>& midiOutputPort,
                                const std::optional<juce::String>& dawInputPort) override;
    ScriptChange importScript(const juce::File& file, bool overwrite) override;
    ScriptChange setFactoryScriptEnabled(const juce::String& name, bool enabled) override;
    ScriptChange removeScript(const juce::String& name) override;

    MidiLearnView learn() override;
    void beginLearn(const ControlTarget& target, const juce::String& name) override;
    bool cancelLearn() override;

    /**
     * @brief Replace how the controllers and the application's bindings are written down.
     *
     * By default they go to Config and the config file is saved; a test keeps its hands off
     * that file.
     */
    void setPersist(std::function<void()> persist) {
        persist_ = std::move(persist);
    }

    /// Replace how the project is told that a binding of its own changed (by default it is marked unsaved).
    void setProjectChanged(std::function<void()> changed) {
        projectChanged_ = std::move(changed);
    }

    /// Replace which MIDI inputs are there (a test has none of its own).
    void setInputs(std::function<juce::Array<juce::MidiDeviceInfo>()> inputs) {
        inputs_ = std::move(inputs);
    }

    /**
     * @brief The application's script engine, which this library does not link.
     *
     * The application owns the Lua controller and fills these with the functions its own
     * Lua page calls (scripting_app.hpp). Left empty, scripts are unavailable.
     */
    struct ScriptHooks {
        /// The user's scripts and the factory ones that are switched on.
        std::function<std::vector<juce::File>()> listed;
        /// Factory scripts that are not switched on.
        std::function<std::vector<juce::File>()> offered;
        std::function<bool(const juce::File&)> isFactory;
        std::function<juce::File()> folder;
        std::function<juce::String()> active;
        std::function<juce::String()> lastError;
        std::function<bool(const juce::File&)> load;
        std::function<void()> unload;
        std::function<bool()> reload;
        /// A script's MIDI output and its own input, by identifier.
        std::function<std::pair<juce::String, juce::String>(const juce::String&)> ports;
        /// Keeps them, and loads the script again if it runs.
        std::function<void(const juce::String&, const juce::String&, const juce::String&)> setPorts;
        std::function<void(const juce::String&, bool)> setFactoryEnabled;
        /// Takes a file away for good, or as near as the platform has it.
        std::function<bool(const juce::File&)> discard;
    };
    void setScriptHooks(ScriptHooks hooks) {
        scripts_ = std::move(hooks);
    }

    /// Replace which MIDI outputs are there (a test has none of its own).
    void setOutputs(std::function<juce::Array<juce::MidiDeviceInfo>()> outputs) {
        outputs_ = std::move(outputs);
    }

    /// Replace where an imported profile is kept (a test keeps out of the user's folder).
    void setProfilesFolder(juce::File folder) {
        profilesFolder_ = std::move(folder);
    }

  private:
    void controllerRegistryChanged() override;
    void bindingRegistryChanged(BindingScope scope) override;
    void midiLearnStateChanged(const ChainNodePath& path, int paramIndex, ControlTarget::Kind owner,
                               bool learning) override;
    void midiLearnCompleted(const ChainNodePath& path, int paramIndex, ControlTarget::Kind owner,
                            const Binding& binding) override;
    void midiLearnCleared(const ChainNodePath& path, int paramIndex, ControlTarget::Kind owner,
                          int numRemoved) override;

    juce::Array<juce::MidiDeviceInfo> liveInputs() const;
    juce::File profilesFolder() const;
    juce::Array<juce::MidiDeviceInfo> liveOutputs() const;
    std::optional<juce::File> listedScript(const juce::String& name) const;
    void persist() const;
    void projectChanged() const;

    std::function<void()> persist_;
    std::function<void()> projectChanged_;
    std::function<juce::Array<juce::MidiDeviceInfo>()> inputs_;
    juce::File profilesFolder_;
    std::function<juce::Array<juce::MidiDeviceInfo>()> outputs_;
    ScriptHooks scripts_;
    std::int64_t revision_ = 1;
};

}  // namespace magda
