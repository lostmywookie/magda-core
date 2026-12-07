// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// What a `--windowless` launch stands on: the live API wired to a timeline controller and
// an engine with no main window anywhere. The window calls the same attachTimelineToApi,
// so these are its transport bar's and its ruler's routes too.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "RemoteTestScopes.hpp"
#include "TestAudioEngine.hpp"
#include "magda/daw/api/magda_api_live.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/api/timeline_api_attach.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/ui/state/TimelineController.hpp"
#include "magda/daw/ui/state/TimelineEvents.hpp"

using namespace magda;
using namespace magda::remote;
using Catch::Approx;
using magda::test::fullyGrantedContext;
using magda::test::TestAudioEngine;

namespace {

juce::var emptyInput() {
    return juce::var(new juce::DynamicObject());
}

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [key, value] : fields)
        result->setProperty(key, value);
    return result;
}

Response run(RemoteApiService& service, const juce::String& name, const juce::var& input) {
    Response captured;
    int completions = 0;
    service.dispatch(name, input, fullyGrantedContext(), [&](Response response) {
        captured = std::move(response);
        ++completions;
    });
    REQUIRE(completions == 1);
    return captured;
}

/// A core with no window: the facade, a stopped engine, and the timeline between them.
struct WindowlessCore {
    /// The service asserts the message thread, and this runner has no MessageManager.
    ScopedMessageThreadAssertionDisabler threadAssertionGuard;
    TestAudioEngine engine;
    TimelineController timeline;
    MagdaApiLive api;
    RemoteApiService service{api};

    WindowlessCore() {
        engine.playing = false;
        engine.recording = false;
        engine.looping = false;
        engine.position = 0.0;
        timeline.addAudioEngineListener(&engine);
    }

    ~WindowlessCore() {
        detachTimelineFromApi(api);
        timeline.removeAudioEngineListener(&engine);
    }
};

}  // namespace

TEST_CASE("Without a window or a timeline the transport writes go nowhere",
          "[remote][windowless]") {
    WindowlessCore core;

    REQUIRE(run(core.service, "transport.play", emptyInput()).ok);
    CHECK_FALSE(core.engine.playing);
    CHECK_FALSE(core.timeline.getState().playhead.isPlaying);

    // Reading answers an empty timeline; a write says there is none to write to.
    REQUIRE(run(core.service, "markers.list", emptyInput()).ok);
    const auto marker =
        run(core.service, "markers.create", object({{"positionBeats", 16.0}, {"name", "Chorus"}}));
    REQUIRE_FALSE(marker.ok);
    CHECK(marker.error.code == ErrorCode::Conflict);
}

TEST_CASE("An attached timeline carries the transport to the engine with no window",
          "[remote][windowless]") {
    WindowlessCore core;
    attachTimelineToApi(core.api, core.timeline, core.engine);

    // Seeking while stopped moves the edit position, which is where play starts from.
    REQUIRE(run(core.service, "transport.seek", object({{"positionBeats", 8.0}})).ok);
    CHECK(core.timeline.getState().playhead.editPosition ==
          Approx(core.timeline.getState().beatsToSeconds(8.0)));

    REQUIRE(run(core.service, "transport.play", emptyInput()).ok);
    CHECK(core.engine.playing);
    CHECK(core.engine.position == Approx(core.timeline.getState().beatsToSeconds(8.0)));
    CHECK(core.timeline.getState().playhead.isPlaying);

    // While playing the engine itself is moved: the edit position is only the return point.
    const auto locatesBefore = core.engine.locateCalls;
    REQUIRE(run(core.service, "transport.seek", object({{"positionBeats", 16.0}})).ok);
    CHECK(core.engine.locateCalls > locatesBefore);
    CHECK(core.engine.position == Approx(core.timeline.getState().beatsToSeconds(16.0)));

    REQUIRE(run(core.service, "transport.stop", emptyInput()).ok);
    CHECK_FALSE(core.engine.playing);
    CHECK_FALSE(core.timeline.getState().playhead.isPlaying);

    // The range is an undo step of the project; the controller hears it, so the next
    // loop toggle does not lose it.
    auto& undo = UndoManager::getInstance();
    undo.clearHistory();
    REQUIRE(
        run(core.service, "project.setLoopRange", object({{"startBeat", 4.0}, {"endBeat", 12.0}}))
            .ok);
    REQUIRE(run(core.service, "transport.setLoopEnabled", object({{"enabled", true}})).ok);
    CHECK(core.engine.looping);
    CHECK(core.timeline.getState().loop.enabled);
    CHECK(core.timeline.getState().loop.startBeats == Approx(4.0));
    CHECK(core.timeline.getState().loop.endBeats == Approx(12.0));

    REQUIRE(run(core.service, "transport.setRecording", object({{"recording", true}})).ok);
    CHECK(core.engine.recording);
    REQUIRE(run(core.service, "transport.stop", emptyInput()).ok);
    CHECK_FALSE(core.engine.recording);

    // Leave the project's loop as it was found; the command holds a reference into this facade.
    REQUIRE(undo.undo());
    undo.clearHistory();
}

TEST_CASE("The metronome, the punch region and the markers work with no window",
          "[remote][windowless]") {
    WindowlessCore core;
    int metronomeObserved = 0;
    attachTimelineToApi(core.api, core.timeline, core.engine,
                        {.metronomeChanged = [&](const MetronomeState&) { ++metronomeObserved; },
                         .projectRestored = {}});

    const auto click =
        run(core.service, "metronome.set", object({{"enabled", true}, {"countIn", "1_bar"}}));
    REQUIRE(click.ok);
    CHECK(core.engine.metronome);
    CHECK(core.engine.countInMode != 0);
    // What a window does with it is the window's; the engine has it either way.
    CHECK(metronomeObserved == 1);
    CHECK(static_cast<bool>(run(core.service, "metronome.get", emptyInput()).result["enabled"]));

    REQUIRE(run(core.service, "punch.set", object({{"startBeats", 4.0}, {"endBeats", 12.0}})).ok);
    const auto& punch = core.timeline.getState().punch;
    REQUIRE(punch.isValid());
    CHECK(punch.startBeats == Approx(4.0));
    CHECK(punch.endBeats == Approx(12.0));
    REQUIRE(run(core.service, "punch.clear", emptyInput()).ok);
    CHECK_FALSE(core.timeline.getState().punch.isValid());

    const auto created =
        run(core.service, "markers.create", object({{"positionBeats", 16.0}, {"name", "Chorus"}}));
    REQUIRE(created.ok);
    REQUIRE(core.timeline.getState().markers.size() == 1);
    CHECK(core.timeline.getState().markers.front().name == "Chorus");
    const int markerId = core.timeline.getState().markers.front().id;

    const auto listed = run(core.service, "markers.list", emptyInput());
    REQUIRE(listed.ok);
    REQUIRE(validateJson(listed.result,
                         OperationRegistry::instance().find("markers.list")->outputSchema)
                .empty());

    REQUIRE(run(core.service, "markers.remove", object({{"markerId", markerId}})).ok);
    CHECK(core.timeline.getState().markers.empty());
}

TEST_CASE("A window's observers are optional and a detached timeline is gone again",
          "[remote][windowless]") {
    WindowlessCore core;
    attachTimelineToApi(core.api, core.timeline, core.engine);

    // No observer at all: nothing to call, and the engine still has the click.
    REQUIRE(run(core.service, "metronome.set", object({{"enabled", true}})).ok);
    CHECK(core.engine.metronome);
    REQUIRE(run(core.service, "markers.list", emptyInput()).ok);

    detachTimelineFromApi(core.api);
    CHECK_FALSE(
        run(core.service, "markers.create", object({{"positionBeats", 4.0}, {"name", "Verse"}}))
            .ok);
    REQUIRE(run(core.service, "transport.play", emptyInput()).ok);
    CHECK_FALSE(core.engine.playing);
}
