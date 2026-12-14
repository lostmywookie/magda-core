// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <map>
#include <optional>
#include <vector>

#include "PluginPresetScanner.hpp"

/**
 * @file NativePluginPresets.hpp
 * @brief Presets of plugins that keep them in a format of their own.
 *
 * Few synths install .vstpreset files or expose a program list: their library is
 * a folder of their own files, listed only in their own window. For the ones
 * whose format is open, this reads the library and turns a file into the state
 * the plugin's VST3 component takes.
 */
namespace magda::native_presets {

enum class Library {
    None,
    Surge,  ///< Surge XT: .fxp around the state the plugin itself saves
    Vital,  ///< Vital: .vital, the JSON the plugin saves
    Dexed,  ///< Dexed: .syx, 32 DX7 voices to a file
};

Library libraryOf(const DeviceInfo& device);

/// Where one library keeps its presets: a folder, and what its tree is filed under.
struct Root {
    juce::File folder;
    juce::String title;
};

std::vector<Root> rootsOf(Library library);

/// The tree under @p roots, with what each file says about its presets. Unsorted.
std::vector<PluginPresetScanner::Entry> scan(Library library, const std::vector<Root>& roots);

/**
 * @brief The component state that loads preset @p item of @p file.
 *
 * @param current What the plugin's component holds now, for a format that says
 *        less than the whole state (a DX7 voice knows nothing of Dexed's filter).
 * @return Nullopt for a file that is not what its extension says.
 */
std::optional<juce::MemoryBlock> componentState(const juce::File& file, int item,
                                                const juce::MemoryBlock& current);

/// Whether componentState() reads files of this kind.
bool isNativeFile(const juce::File& file);

/**
 * @brief The names the current patch gives the plugin's macros, by macro number from 1.
 *
 * Only for a plugin whose parameter names do not say it themselves (Vital).
 */
std::map<int, juce::String> macroNames(const DeviceInfo& device);

}  // namespace magda::native_presets
