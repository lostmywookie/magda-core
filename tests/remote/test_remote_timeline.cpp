// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/daw/api/remote_service.hpp"

using namespace magda;
using namespace magda::remote;
using magda::test::fullyGrantedContext;
using magda::test::MockMagdaApi;

namespace {

/// The service asserts it runs on the JUCE message thread, and the test runner has
/// no MessageManager.
struct MessageThreadRelaxation {
    ScopedMessageThreadAssertionDisabler disabler;
};

juce::var emptyInput() {
    return juce::var(new juce::DynamicObject());
}

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [key, value] : fields)
        result->setProperty(key, value);
    return result;
}

Response run(RemoteApiService& service, const juce::String& name, const juce::var& input,
             RequestContext context = fullyGrantedContext()) {
    Response captured;
    int completions = 0;
    service.dispatch(name, input, context, [&](Response response) {
        captured = std::move(response);
        ++completions;
    });
    REQUIRE(completions == 1);
    return captured;
}

bool matchesSchema(const Response& response, const char* operation) {
    return validateJson(response.result, OperationRegistry::instance().find(operation)->outputSchema)
        .empty();
}

}  // namespace

TEST_CASE("metronome.set changes what it is given and nothing else", "[remote][timeline]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto initial = run(service, "metronome.get", emptyInput());
    REQUIRE(initial.ok);
    REQUIRE(matchesSchema(initial, "metronome.get"));
    REQUIRE_FALSE(static_cast<bool>(initial.result["enabled"]));
    REQUIRE(initial.result["countIn"].toString() == "none");

    const auto on = run(service, "metronome.set", object({{"enabled", true}}));
    REQUIRE(on.ok);
    REQUIRE(matchesSchema(on, "metronome.set"));
    REQUIRE(static_cast<bool>(on.result["enabled"]));
    REQUIRE(on.result["countIn"].toString() == "none");
    // The window keeps none of this in its undo history, so neither does the API.
    REQUIRE(on.revision == INITIAL_REVISION);

    const auto counted = run(service, "metronome.set", object({{"countIn", "2_beats"}}));
    REQUIRE(counted.ok);
    REQUIRE(static_cast<bool>(counted.result["enabled"]));
    REQUIRE(counted.result["countIn"].toString() == "2_beats");
    REQUIRE(api.timeline_.metronomeState.countInMode == 3);

    const auto same = run(service, "metronome.set", object({{"enabled", true}}));
    REQUIRE(same.ok);
    REQUIRE(same.result["countIn"].toString() == "2_beats");

    REQUIRE_FALSE(run(service, "metronome.set", emptyInput()).ok);
    REQUIRE_FALSE(run(service, "metronome.set", object({{"countIn", "3_bars"}})).ok);
}

TEST_CASE("punch.set takes a region, then its two ends", "[remote][timeline]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto none = run(service, "punch.get", emptyInput());
    REQUIRE(none.ok);
    REQUIRE(matchesSchema(none, "punch.get"));
    REQUIRE(none.result["region"].isVoid());
    REQUIRE_FALSE(static_cast<bool>(none.result["inEnabled"]));

    // Without a region there is nothing to switch on.
    const auto early = run(service, "punch.set", object({{"inEnabled", true}}));
    REQUIRE_FALSE(early.ok);
    REQUIRE(early.error.code == ErrorCode::Conflict);

    REQUIRE_FALSE(run(service, "punch.set", emptyInput()).ok);
    REQUIRE_FALSE(run(service, "punch.set", object({{"startBeats", 4.0}})).ok);
    REQUIRE_FALSE(
        run(service, "punch.set", object({{"startBeats", 8.0}, {"endBeats", 8.0}})).ok);

    // A first region records between its ends.
    const auto set = run(service, "punch.set", object({{"startBeats", 4.0}, {"endBeats", 12.0}}));
    REQUIRE(set.ok);
    REQUIRE(matchesSchema(set, "punch.set"));
    REQUIRE(static_cast<double>(set.result["region"]["startBeats"]) == 4.0);
    REQUIRE(static_cast<double>(set.result["region"]["endBeats"]) == 12.0);
    REQUIRE(static_cast<bool>(set.result["inEnabled"]));
    REQUIRE(static_cast<bool>(set.result["outEnabled"]));
    REQUIRE(set.revision == INITIAL_REVISION);

    const auto open = run(service, "punch.set", object({{"outEnabled", false}}));
    REQUIRE(open.ok);
    REQUIRE(static_cast<bool>(open.result["inEnabled"]));
    REQUIRE_FALSE(static_cast<bool>(open.result["outEnabled"]));
    REQUIRE(static_cast<double>(open.result["region"]["endBeats"]) == 12.0);

    // A region and its ends in one call.
    const auto both = run(service, "punch.set",
                          object({{"startBeats", 16.0},
                                  {"endBeats", 20.0},
                                  {"inEnabled", false},
                                  {"outEnabled", true}}));
    REQUIRE(both.ok);
    REQUIRE(static_cast<double>(both.result["region"]["startBeats"]) == 16.0);
    REQUIRE_FALSE(static_cast<bool>(both.result["inEnabled"]));
    REQUIRE(static_cast<bool>(both.result["outEnabled"]));

    const auto cleared = run(service, "punch.clear", emptyInput());
    REQUIRE(cleared.ok);
    REQUIRE(matchesSchema(cleared, "punch.clear"));
    REQUIRE(cleared.result["region"].isVoid());
    REQUIRE_FALSE(static_cast<bool>(cleared.result["outEnabled"]));
    REQUIRE(run(service, "punch.clear", emptyInput()).ok);
}

TEST_CASE("markers are created, changed and removed by id", "[remote][timeline]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto empty = run(service, "markers.list", emptyInput());
    REQUIRE(empty.ok);
    REQUIRE(matchesSchema(empty, "markers.list"));
    REQUIRE(empty.result.getArray()->isEmpty());

    const auto chorus =
        run(service, "markers.create", object({{"positionBeats", 16.0}, {"name", "Chorus"}}));
    REQUIRE(chorus.ok);
    REQUIRE(matchesSchema(chorus, "markers.create"));
    REQUIRE(chorus.result["name"].toString() == "Chorus");
    REQUIRE(static_cast<juce::int64>(chorus.result["colourArgb"]) == 0xFF9E9E9E);
    REQUIRE(chorus.revision == INITIAL_REVISION);
    const int chorusId = chorus.result["id"];

    // No name: the timeline gives one. A colour is kept.
    const auto intro = run(service, "markers.create",
                           object({{"positionBeats", 0.0}, {"colourArgb", 0xFF3366CCLL}}));
    REQUIRE(intro.ok);
    REQUIRE(intro.result["name"].toString().isNotEmpty());
    REQUIRE(static_cast<juce::int64>(intro.result["colourArgb"]) == 0xFF3366CCLL);
    const int introId = intro.result["id"];
    REQUIRE(introId != chorusId);

    // Two markers never share a place: the one already there is the answer.
    const auto again =
        run(service, "markers.create", object({{"positionBeats", 16.0}, {"name", "Other"}}));
    REQUIRE(again.ok);
    REQUIRE(static_cast<int>(again.result["id"]) == chorusId);
    REQUIRE(again.result["name"].toString() == "Chorus");

    const auto listed = run(service, "markers.list", emptyInput());
    REQUIRE(matchesSchema(listed, "markers.list"));
    REQUIRE(listed.result.getArray()->size() == 2);
    REQUIRE(static_cast<int>((*listed.result.getArray())[0]["id"]) == introId);

    const auto moved = run(service, "markers.update",
                           object({{"markerId", introId}, {"positionBeats", 32.0}}));
    REQUIRE(moved.ok);
    REQUIRE(matchesSchema(moved, "markers.update"));
    REQUIRE(static_cast<double>(moved.result["positionBeats"]) == 32.0);
    REQUIRE(static_cast<juce::int64>(moved.result["colourArgb"]) == 0xFF3366CCLL);
    const auto reordered = run(service, "markers.list", emptyInput());
    REQUIRE(static_cast<int>((*reordered.result.getArray())[0]["id"]) == chorusId);

    const auto renamed = run(service, "markers.update",
                             object({{"markerId", chorusId}, {"name", "  Refrain "}}));
    REQUIRE(renamed.ok);
    REQUIRE(renamed.result["name"].toString() == "Refrain");
    REQUIRE(static_cast<double>(renamed.result["positionBeats"]) == 16.0);

    REQUIRE_FALSE(run(service, "markers.update", object({{"markerId", chorusId}})).ok);
    REQUIRE_FALSE(
        run(service, "markers.update", object({{"markerId", chorusId}, {"name", " "}})).ok);
    const auto missing =
        run(service, "markers.update", object({{"markerId", 99}, {"name", "Nowhere"}}));
    REQUIRE_FALSE(missing.ok);
    REQUIRE(missing.error.code == ErrorCode::NotFound);

    const auto removed = run(service, "markers.remove", object({{"markerId", chorusId}}));
    REQUIRE(removed.ok);
    REQUIRE(matchesSchema(removed, "markers.remove"));
    REQUIRE(removed.result.getArray()->size() == 1);
    REQUIRE(static_cast<int>((*removed.result.getArray())[0]["id"]) == introId);
    REQUIRE(run(service, "markers.remove", object({{"markerId", chorusId}})).error.code ==
            ErrorCode::NotFound);
}

TEST_CASE("without a timeline the reads answer and the writes refuse", "[remote][timeline]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    api.timeline_.attached = false;
    RemoteApiService service(api);

    REQUIRE(run(service, "metronome.get", emptyInput()).ok);
    REQUIRE(run(service, "punch.get", emptyInput()).ok);
    REQUIRE(run(service, "markers.list", emptyInput()).ok);

    for (const auto& [name, input] :
         std::initializer_list<std::pair<const char*, juce::var>>{
             {"metronome.set", object({{"enabled", true}})},
             {"punch.set", object({{"startBeats", 0.0}, {"endBeats", 4.0}})},
             {"punch.clear", emptyInput()},
             {"markers.create", object({{"positionBeats", 4.0}})},
             {"markers.update", object({{"markerId", 1}, {"name", "A"}})},
             {"markers.remove", object({{"markerId", 1}})}}) {
        const auto refused = run(service, name, input);
        INFO(name);
        REQUIRE_FALSE(refused.ok);
        REQUIRE(refused.error.code == ErrorCode::Conflict);
    }
}

TEST_CASE("the timeline's writes ask for the scope of what they change", "[remote][timeline]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    RequestContext reader = fullyGrantedContext();
    reader.scopes = {Scope::Read};
    REQUIRE(run(service, "markers.list", emptyInput(), reader).ok);
    const auto denied =
        run(service, "markers.create", object({{"positionBeats", 4.0}}), reader);
    REQUIRE_FALSE(denied.ok);
    REQUIRE(denied.error.code == ErrorCode::PermissionDenied);
    REQUIRE(api.timeline_.markerList.empty());
    REQUIRE_FALSE(run(service, "metronome.set", object({{"enabled", true}}), reader).ok);
    REQUIRE_FALSE(api.timeline_.metronomeState.enabled);
}
