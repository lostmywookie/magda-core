// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <map>
#include <span>
#include <vector>

#include "ParameterInfo.hpp"

/**
 * @file QuickControls.hpp
 * @brief The few parameters of a device worth having at hand.
 *
 * A synth with hundreds of parameters usually names a handful for its player:
 * macros a patch assigns, or the performance knobs a preset browser shows. They
 * are ordinary parameters, recognisable only by what they are called.
 */
namespace magda {

/// Why a parameter is among the quick controls.
enum class QuickControlOrigin {
    Chosen,      ///< the user made it visible in Configure Parameters
    Macro,       ///< the plugin's own macro or performance knob
    Recognised,  ///< named like a sound's main controls (cutoff, attack, mix, ...)
};

struct QuickControl {
    int paramIndex = -1;
    juce::String label;  ///< what to write under it; the macro's own name where it has one
    QuickControlOrigin origin = QuickControlOrigin::Recognised;

    bool operator==(const QuickControl&) const = default;
};

inline constexpr int kMaxQuickControls = 8;
/// What the user picked may be a longer row than what is picked for them.
inline constexpr int kMaxChosenControls = 16;

/**
 * @brief Up to kMaxQuickControls of @p parameters, the most useful first.
 *
 * What the user chose stands alone, up to kMaxChosenControls. Otherwise the macros the patch uses,
 * then recognised parameters up to the limit.
 *
 * @param visible    Slots the user chose (DeviceInfo::visibleParameters).
 * @param macroNames Names the patch gives macros, by number, where the
 *                   parameters do not carry them.
 */
std::vector<QuickControl> quickControls(std::span<const ParameterInfo> parameters,
                                        const std::vector<int>& visible,
                                        const std::map<int, juce::String>& macroNames = {});

}  // namespace magda
