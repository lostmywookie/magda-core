// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>
#include <optional>
#include <vector>

#include "../core/ControlTarget.hpp"

/**
 * @file
 * @brief Hardware controllers, what their controls are bound to, and MIDI learn.
 *
 * Three things the Controllers page of the settings and the "Learn" entry of a parameter's
 * menu do in the window. A controller is a row made from a profile (a JSON description of a
 * surface) and a MIDI input; it is enabled while its profile's bindings are registered. A
 * binding ties one control (a CC, a note, an OSC address) to a target. MIDI learn arms one
 * target and binds it to the next control that moves.
 */

namespace magda {

struct ControllerView {
    juce::String id;
    juce::String name;
    juce::String vendor;
    juce::String profileId;
    juce::String inputPort;      // MIDI input identifier; empty when none is chosen
    juce::String inputPortName;  // its name when it was chosen
    bool enabled = false;        // its bindings are registered
    bool connected = false;      // its input is there right now
    int bindings = 0;
};

struct ControllerProfileView {
    juce::String id;
    juce::String vendor;
    juce::String name;
    int controls = 0;
};

struct ControllerPortView {
    juce::String id;
    juce::String name;
};

struct ControllersView {
    std::vector<ControllerView> controllers;
    std::vector<ControllerProfileView> profiles;
    std::vector<ControllerPortView> inputs;
    std::int64_t revision = 0;
    /// Where the user's own profiles are kept: a profile file put there is listed.
    juce::String profilesFolder;
};

/** @brief What became of a profile file handed over to be kept. */
struct ProfileImport {
    enum class Status { Imported, NotFound, Invalid, Exists, Failed };
    Status status = Status::Failed;
    juce::String profileId;
    /// What is wrong with the file, or why it could not be kept.
    juce::String message;
};

struct BindingView {
    juce::String id;
    bool project = false;  // saved with the project; otherwise with the application
    bool osc = false;
    juce::String port;            // MIDI: the port a learned binding listens to
    juce::String controllerId;    // MIDI: the controller it belongs to; empty when none
    juce::String controllerName;  // empty when the controller is gone
    juce::String message;         // cc | note | pitch_bend | nrpn
    int channel = 0;              // 1..16, 0 for any
    int number = 0;
    juce::String oscAddress;
    int oscArgIndex = 0;
    juce::String targetKind;              // control | alias | resolver
    juce::String targetName;              // the alias, or the resolver with its arguments
    std::optional<ControlTarget> target;  // what it drives right now, where that can be told
    juce::String mode;                    // absolute | relative_2scomp | ... | toggle
    float min = 0.0f;
    float max = 1.0f;
    juce::String curve;  // linear | log | exp | scurve
};

/** @brief What may change of a binding; a field left out keeps its value. */
struct BindingEdit {
    std::optional<juce::String> mode;  // as BindingView::mode
    std::optional<float> min;
    std::optional<float> max;  // below min inverts the control
    std::optional<juce::String> curve;  // as BindingView::curve
};

enum class BindingUpdateStatus { Updated, Unchanged, NotFound, OfProfile };

struct BindingsView {
    std::vector<BindingView> bindings;
    std::int64_t revision = 0;
};

struct MidiLearnView {
    bool learning = false;
    std::optional<ControlTarget> target;
    juce::String name;
    /// Moves whenever a controller or a binding changes: a learn that ended shows here.
    std::int64_t revision = 0;
};

class ControllersApi {
  public:
    virtual ~ControllersApi() = default;

    virtual ControllersView controllers() = 0;
    /// Adds a controller from a profile. Returns what is wrong, or nothing; @p newId then names it.
    virtual juce::String addController(const juce::String& profileId, const juce::String& inputPort,
                                       juce::String& newId) = 0;
    /// Changes the input (empty for none) and whether it is enabled. Returns what is wrong.
    virtual juce::String updateController(const juce::String& id,
                                          const std::optional<juce::String>& inputPort,
                                          const std::optional<bool>& enabled) = 0;
    virtual bool removeController(const juce::String& id) = 0;
    /**
     * Keep a profile file among the user's own, as "Add profile" of the Controllers page
     * does, and list it. A file that is no profile is Invalid; one whose id the user
     * already has a profile for is Exists unless @p overwrite.
     */
    virtual ProfileImport importProfile(const juce::File& file, bool overwrite) = 0;

    virtual BindingsView bindings() = 0;
    virtual bool removeBinding(const juce::String& id) = 0;
    /**
     * How a binding turns what its control sends into a value: the mode, the range and
     * the curve. A rule of a controller's profile is OfProfile: it is made anew from the
     * profile whenever the controller is switched on.
     */
    virtual BindingUpdateStatus updateBinding(const juce::String& id, const BindingEdit& edit) = 0;
    /// Removes what was learned for a target; a macro keeps its controller's own binding.
    virtual int clearBindings(const ControlTarget& target) = 0;

    virtual MidiLearnView learn() = 0;
    virtual void beginLearn(const ControlTarget& target, const juce::String& name) = 0;
    /// False when nothing was armed.
    virtual bool cancelLearn() = 0;
};

}  // namespace magda
