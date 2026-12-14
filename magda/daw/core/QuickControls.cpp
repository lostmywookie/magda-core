// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "QuickControls.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <tuple>

namespace magda {

namespace {

struct Macro {
    int number = 0;
    juce::String name;    ///< empty when the parameter only has a number
    bool unused = false;  ///< the plugin says the patch does nothing with it
};

/// "Macro 3", "Macro 3: Wobble", "M3: Wobble", "M3: -" (Surge XT's unassigned one).
std::optional<Macro> macroOf(const juce::String& parameterName) {
    const auto text = parameterName.trim();
    juce::String rest;
    if (text.startsWithIgnoreCase("macro"))
        rest = text.substring(5).trimCharactersAtStart(" _#");
    else if (text.startsWithIgnoreCase("m") && text.containsChar(':'))
        rest = text.substring(1);
    else
        return std::nullopt;

    const auto digits = rest.initialSectionContainingOnly("0123456789");
    if (digits.isEmpty())
        return std::nullopt;
    Macro macro{.number = digits.getIntValue()};
    const auto after = rest.substring(digits.length()).trim();
    if (after.isEmpty())
        return macro;
    if (!after.startsWithChar(':') && !after.startsWithChar('-'))
        return std::nullopt;  // "Macro 1 Depth" is about a macro, not one
    macro.name = after.substring(1).trim();
    macro.unused = macro.name.isEmpty() || macro.name == "-";
    return macro;
}

/// The knobs Arturia's Analog Lab and V Collection give every preset. Taken from their
/// manuals: three of the four together are what tells them from a lone "Time" of a delay.
constexpr std::array kPerformanceKnobs = {"Brightness", "Timbre", "Time", "Movement"};
constexpr std::array kPerformanceMore = {"FX A", "FX B", "Delay", "Reverb"};

/// A sound's main control: the names it goes by, the best first, and the section
/// of a large synth it is meant to be in.
struct MainControl {
    int priority;
    std::array<const char*, 3> names;
    std::array<const char*, 4> section = {};
};

constexpr std::array<const char*, 4> kFilter = {"filter", "", "", ""};
constexpr std::array<const char*, 4> kAmpEnvelope = {"amp", "envelope", "env", "eg"};

/// In the order they are shown; the priority says which go when there is no room.
constexpr std::array<MainControl, 20> kMainControls = {{
    {1, {"cutoff", "filter freq", "frequency"}, kFilter},
    {2, {"resonance", "reso", "filter q"}, kFilter},
    {3, {"threshold", "", ""}},
    {4, {"ratio", "", ""}},
    {5, {"attack", "", ""}, kAmpEnvelope},
    {7, {"decay", "", ""}, kAmpEnvelope},
    {8, {"sustain", "", ""}, kAmpEnvelope},
    {6, {"release", "", ""}, kAmpEnvelope},
    {9, {"drive", "saturation", "distortion"}},
    {11, {"delay time", "reverb time", "time"}},
    {12, {"size", "", ""}},
    {13, {"feedback", "", ""}},
    {14, {"tone", "brightness", "colour"}},
    {15, {"rate", "speed", ""}},
    {16, {"depth", "amount", ""}},
    {17, {"width", "detune", "spread"}},
    {18, {"algorithm", "", ""}},
    {19, {"glide", "portamento", ""}},
    {10, {"mix", "dry/wet", "wet"}},
    {20, {"volume", "output", "gain"}},
}};

/// Sections of a synth whose controls are no one's first reach, though named like them.
constexpr std::array kSideSections = {
    "lfo",  "eq",         "link",       "osc",    "oscillator", "op",     "unison", "noise",
    "ring", "formant",    "fx",         "chorus", "flanger",    "phaser", "delay",  "reverb",
    "echo", "compressor", "distortion", "band",   "low",        "high",   "pitch"};
/// Fewer found than this, and the plugin is one of those sections itself.
constexpr int kEnoughMainControls = 4;

/// Where @p name has @p word, as a word of its own; -1 if nowhere.
int wordAt(const juce::String& name, const juce::String& word) {
    auto at = name.indexOfIgnoreCase(word);
    while (at >= 0) {
        const auto end = at + word.length();
        const auto bounded =
            (at == 0 || !juce::CharacterFunctions::isLetter(name[at - 1])) &&
            (end >= name.length() || !juce::CharacterFunctions::isLetter(name[end]));
        if (bounded)
            return at;
        at = name.indexOfIgnoreCase(at + 1, word);
    }
    return -1;
}

bool hasWord(const juce::String& name, const juce::String& word) {
    return wordAt(name, word) >= 0;
}

const ParameterInfo* namedExactly(std::span<const ParameterInfo> parameters, const char* name) {
    const auto found = std::ranges::find_if(parameters, [name](const ParameterInfo& parameter) {
        return parameter.name.trim().equalsIgnoreCase(name);
    });
    return found != parameters.end() ? &*found : nullptr;
}

bool inSideSection(const juce::String& name) {
    return std::ranges::any_of(kSideSections,
                               [&name](const char* section) { return hasWord(name, section); });
}

/// A recognised parameter and what is left to call it without its section:
/// "A Amp EG Attack" is "Attack".
struct Recognised {
    int priority = 0;
    const ParameterInfo* parameter = nullptr;
    juce::String label;
};

/// Of the parameters a control's name finds: no side section's if there is another,
/// then its own section's, then the shortest name, then the plugin's order.
Recognised bestFor(std::span<const ParameterInfo> parameters, const MainControl& control,
                   bool sideSections) {
    const auto rank = [&control](const juce::String& name) {
        const bool own = std::ranges::any_of(control.section, [&name](const char* section) {
            return section != nullptr && *section != '\0' && hasWord(name, section);
        });
        return std::tuple{inSideSection(name), !own, name.length()};
    };
    for (const auto* name : control.names) {
        if (*name == '\0')
            continue;
        const ParameterInfo* best = nullptr;
        for (const auto& parameter : parameters)
            if (parameter.scale != ParameterScale::Boolean && hasWord(parameter.name, name) &&
                (sideSections || !inSideSection(parameter.name)) &&
                (best == nullptr || rank(parameter.name) < rank(best->name)))
                best = &parameter;
        if (best != nullptr)
            return {control.priority, best, best->name.substring(wordAt(best->name, name)).trim()};
    }
    return {};
}

/// The main controls @p shown does not have yet, as many as there is room for,
/// in the order they are shown.
std::vector<Recognised> mainControls(std::span<const ParameterInfo> parameters,
                                     const std::vector<QuickControl>& shown) {
    const auto find = [&](bool sideSections) {
        std::vector<Recognised> found;
        for (const auto& control : kMainControls)
            if (auto best = bestFor(parameters, control, sideSections); best.parameter != nullptr)
                if (!std::ranges::contains(found, best.parameter, &Recognised::parameter) &&
                    !std::ranges::contains(shown, best.parameter->paramIndex,
                                           &QuickControl::paramIndex))
                    found.push_back(std::move(best));
        return found;
    };
    auto found = find(false);
    if (static_cast<int>(found.size()) < kEnoughMainControls)
        found = find(true);

    const auto room =
        static_cast<size_t>(std::max(0, kMaxQuickControls - static_cast<int>(shown.size())));
    while (found.size() > room)
        found.erase(std::ranges::max_element(found, {}, &Recognised::priority));
    return found;
}

}  // namespace

std::vector<QuickControl> quickControls(std::span<const ParameterInfo> parameters,
                                        const std::vector<int>& visible,
                                        const std::map<int, juce::String>& macroNames) {
    std::vector<QuickControl> result;
    const auto add = [&result](const ParameterInfo& parameter, juce::String label,
                               QuickControlOrigin origin) {
        const auto limit =
            origin == QuickControlOrigin::Chosen ? kMaxChosenControls : kMaxQuickControls;
        if (static_cast<int>(result.size()) < limit &&
            !std::ranges::contains(result, parameter.paramIndex, &QuickControl::paramIndex))
            result.push_back({parameter.paramIndex, std::move(label), origin});
    };

    for (const auto slot : visible) {
        const auto found = std::ranges::find(parameters, slot, &ParameterInfo::paramIndex);
        if (found != parameters.end())
            add(*found, found->name, QuickControlOrigin::Chosen);
    }
    if (!result.empty())
        return result;

    // Macros the patch names come before ones that only have a number.
    std::vector<std::pair<const ParameterInfo*, Macro>> macros;
    for (const auto& parameter : parameters)
        if (auto macro = macroOf(parameter.name)) {
            if (const auto named = macroNames.find(macro->number); named != macroNames.end())
                macro->name = named->second;
            if (!macro->unused)
                macros.emplace_back(&parameter, std::move(*macro));
        }
    for (const auto named : {true, false})
        for (const auto& [parameter, macro] : macros)
            if (macro.name.isNotEmpty() == named)
                add(*parameter, named ? macro.name : parameter->name.trim(),
                    QuickControlOrigin::Macro);

    if (std::ranges::count_if(kPerformanceKnobs, [&](const char* name) {
            return namedExactly(parameters, name) != nullptr;
        }) >= 3) {
        for (const auto* name : kPerformanceKnobs)
            if (const auto* parameter = namedExactly(parameters, name))
                add(*parameter, parameter->name, QuickControlOrigin::Macro);
        for (const auto* name : kPerformanceMore)
            for (const auto& parameter : parameters)
                if (parameter.name.trim().startsWithIgnoreCase(name)) {
                    add(parameter, parameter.name, QuickControlOrigin::Macro);
                    break;
                }
    }

    // A short name is no use when a macro of the patch has it already.
    for (const auto& control : mainControls(parameters, result))
        add(*control.parameter,
            std::ranges::contains(result, control.label, &QuickControl::label)
                ? control.parameter->name
                : control.label,
            QuickControlOrigin::Recognised);

    // Nothing has a familiar name: the plugin's own order is the best guess left.
    if (result.empty())
        for (const auto& parameter : parameters)
            add(parameter, parameter.name, QuickControlOrigin::Recognised);
    return result;
}

}  // namespace magda
