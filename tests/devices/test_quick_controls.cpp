// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/QuickControls.hpp"

using namespace magda;

namespace {

std::vector<ParameterInfo> named(std::initializer_list<const char*> names) {
    std::vector<ParameterInfo> parameters;
    for (const auto* name : names) {
        ParameterInfo parameter;
        // Slots 0 and 1 are the host's own, as on every hosted plugin.
        parameter.paramIndex = static_cast<int>(parameters.size()) + 2;
        parameter.name = name;
        parameters.push_back(std::move(parameter));
    }
    return parameters;
}

std::vector<juce::String> labels(const std::vector<QuickControl>& controls) {
    std::vector<juce::String> result;
    for (const auto& control : controls)
        result.push_back(control.label);
    return result;
}

using Labels = std::vector<juce::String>;

}  // namespace

TEST_CASE("Macros a patch names come first, under those names", "[devices][quick-controls]") {
    const auto controls = quickControls(
        named({"M1: Wobble", "M2: -", "M3: Air", "Filter Cutoff", "Macro 1 Depth"}), {});
    REQUIRE(controls.size() >= 3);
    CHECK(controls[0] == QuickControl{2, "Wobble", QuickControlOrigin::Macro});
    CHECK(controls[1] == QuickControl{4, "Air", QuickControlOrigin::Macro});
    CHECK(controls[2] == QuickControl{5, "Cutoff", QuickControlOrigin::Recognised});
    for (const auto& control : controls)
        CHECK(control.paramIndex != 3);
}

TEST_CASE("Names from the patch go to macros that only have numbers", "[devices][quick-controls]") {
    const auto controls =
        quickControls(named({"Chorus Delay 1", "Macro 1", "Macro 2"}), {}, {{2, "GRIT"}});
    REQUIRE(controls.size() >= 2);
    CHECK(controls[0].label == "GRIT");
    CHECK(controls[0].paramIndex == 4);
    CHECK(controls[1].label == "Macro 1");
}

TEST_CASE("The user's own choice stands alone", "[devices][quick-controls]") {
    const auto controls = quickControls(named({"Macro 1", "Cutoff", "Odd one"}), {4, 99});
    REQUIRE(controls.size() == 1);
    CHECK(controls[0] == QuickControl{4, "Odd one", QuickControlOrigin::Chosen});
}

TEST_CASE("Performance knobs are recognised together, not one by one",
          "[devices][quick-controls]") {
    CHECK(labels(quickControls(named({"Master Volume", "Movement", "Time", "Brightness", "Timbre",
                                      "Reverb Volume", "FX A Dry/Wet", "Algorithm"}),
                               {})) == Labels{"Brightness", "Timbre", "Time", "Movement",
                                              "FX A Dry/Wet", "Reverb Volume", "Algorithm",
                                              "Volume"});
    const auto delay = quickControls(named({"Time", "Feedback", "Mix"}), {});
    REQUIRE(delay.size() == 3);
    CHECK(delay[0].origin == QuickControlOrigin::Recognised);
    CHECK(labels(delay) == Labels{"Time", "Feedback", "Mix"});
}

TEST_CASE("Main controls prefer the plain name and never run past the limit",
          "[devices][quick-controls]") {
    const auto synth = quickControls(
        named({"Chorus Filter Cutoff", "Cutoff", "Resonance", "Decayed Thing", "Env Decay"}), {});
    CHECK(labels(synth) == Labels{"Cutoff", "Resonance", "Decay"});

    const auto many = quickControls(named({"Cutoff", "Resonance", "Drive", "Mix", "Decay",
                                           "Feedback", "Attack", "Release", "Sustain", "Rate"}),
                                    {});
    CHECK(static_cast<int>(many.size()) == kMaxQuickControls);

    // Surge XT's and Vital's own names, in their order.
    CHECK(labels(quickControls(
              named({"A Volume", "A Waveshaper Drive", "A Link Resonance", "A Osc 1 Sub Mix",
                     "A Filter 1 Cutoff", "A Filter 1 Resonance", "A Amp EG Attack",
                     "A Amp EG Attack Shape", "A Amp EG Release", "A Filter EG Attack",
                     "A LFO 1 Attack", "A LFO 1 Decay"}),
              {})) == Labels{"Cutoff", "Resonance", "Attack", "Release", "Drive", "Volume"});
    // One of the patch's macros has the short name.
    CHECK(labels(quickControls(named({"M1: Cutoff", "A Filter 1 Cutoff"}), {})) ==
          Labels{"Cutoff", "A Filter 1 Cutoff"});
    CHECK(
        labels(quickControls(named({"Macro 1", "Macro 2", "Macro 3", "Macro 4", "Compressor Attack",
                                    "Envelope 1 Attack", "Envelope 1 Release", "EQ Low Cutoff",
                                    "Filter 1 Cutoff", "Filter 1 Resonance", "Volume"}),
                             {})) == Labels{"Macro 1", "Macro 2", "Macro 3", "Macro 4", "Cutoff",
                                            "Resonance", "Attack", "Release"});

    CHECK(labels(quickControls(named({"Foo", "Bar"}), {})) == Labels{"Foo", "Bar"});
    CHECK(quickControls({}, {}).empty());
}
